#include "type_inference_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/function_signatures.hpp"
namespace quesail::sql::compiler {
namespace type_inference_detail {

SqlType TypeInferenceEngine::oracleNullFunction(const ModelSelect &q, const ModelExpression &e,
                             const std::vector<SqlType> &operands, bool compare) {
    auto result = compare ? operands.front() : common(operands);
    if (c.options.extension == SqlExtension::None) {
      // COALESCE considers every result arm, including those that cannot
      // execute. NULLIF compares its two operands in the promoted domain.
      bool numbers = false, dates = false, text = false, unknown = false;
      int bits = 0;
      for (std::size_t i = 0; i < operands.size(); ++i) {
        const auto &arg = operands[i];
        if (arg.family == TypeFamily::Null) continue;
        const auto kind = valueCategory(arg);
        if (oracleNumeric(kind)) {
          numbers = true;
          if (arg.family == TypeFamily::Floating) bits = std::max(bits, arg.bits.value_or(0));
        } else if (oracleTemporal(arg)) dates = true;
        else if (kind == ValueType::String) text = true;
        else unknown = true;
        if ((numbers && dates) || (compare && text && (numbers || dates))) {
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.at(i)).origin,
                   compare ? "Oracle NULLIF requires comparable operands of the same type or two numeric operands" :
                             "Oracle COALESCE cannot mix numbers and temporal values");
          return {};
        }
      }
      if (numbers) {
        result = {};
        // A missing column type can still promote a NUMBER to BINARY_DOUBLE.
        if (!unknown && !text) {
          result.family = bits ? TypeFamily::Floating : TypeFamily::Decimal;
          if (bits) result.bits = bits;
        }
      }
    }
    if (compare) {
      result.nullability = Nullability::Nullable;
      if (operands.back().family == TypeFamily::Null)
        result.nullability = operands.front().nullability;
    } else {
      result.nullability = combined(operands);
      for (const auto &arg : operands)
        if (arg.nullability == Nullability::NotNull) { result.nullability = Nullability::NotNull; break; }
    }
    if (const auto proof = oracleLiteralNullResult(c.model.sourceProfile(q), q, e))
      result.nullability = proof->value ? Nullability::NotNull : Nullability::Nullable;
    return result;
  }

SqlType TypeInferenceEngine::oracleExtremum(const ModelSelect &q, const ModelExpression &e,
                         const std::vector<SqlType> &operands) {
    const auto nullable = combined(operands);
    if (c.options.extension == SqlExtension::Dameng) {
      auto result = common(operands);
      if (result.family == TypeFamily::Unknown &&
          std::all_of(operands.begin(), operands.end(), [](const SqlType &arg) {
            const auto kind = valueCategory(arg);
            return kind == ValueType::Integer || kind == ValueType::Decimal || kind == ValueType::Null;
          }))
        result = categoryType(ValueType::Decimal, nullable);
      // A nullable operand does not establish a DM session's NULL policy.
      if (nullable != Nullability::NotNull) result.nullability = Nullability::Unknown;
      return result;
    }
    // Oracle selects a domain from the first argument. Character-first
    // comparisons can convert both numbers and dates to strings; direct
    // implicit conversion between numeric and temporal types is unavailable.
    const auto &first = operands.front();
    const auto category = valueCategory(first);
    if (oracleNumeric(category) || oracleTemporal(first)) {
      for (std::size_t i = 1; i < operands.size(); ++i) {
        if (oracleNumeric(category) ? oracleTemporal(operands[i]) : oracleNumeric(valueCategory(operands[i]))) {
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.at(i)).origin,
                   "Oracle GREATEST and LEAST cannot implicitly convert between numbers and temporal values");
          return {};
        }
      }
    }
    SqlType result;
    if (category == ValueType::String) {
      result.family = TypeFamily::VarCharacter;
      result.nationalCharacter = first.nationalCharacter;
      result.characterSet = first.characterSet;
    } else if (oracleNumeric(category)) {
      result.family = TypeFamily::Decimal;
      for (const auto &arg : operands) {
        if (arg.family == TypeFamily::Null) continue;
        const auto kind = valueCategory(arg);
        if (!oracleNumeric(kind) && kind != ValueType::String) {
          result = {};
          break;
        }
        if (arg.family == TypeFamily::Floating) {
          result.family = TypeFamily::Floating;
          result.bits = std::max(result.bits.value_or(0), arg.bits.value_or(0));
        }
      }
    } else if (oracleTemporal(first)) {
      result = first;
    }
    result.nullability = nullable;
    return result;
  }

SqlType TypeInferenceEngine::oracleDecode(const ModelSelect &q, const ModelExpression &e,
                       const std::vector<SqlType> &operands) {
    // expr, (search, result)+, [default]. Only result positions contribute
    // to nullability. A missing default supplies the final nullable arm.
    std::vector<SqlType> results;
    for (std::size_t i = 2; i < operands.size(); i += 2) results.push_back(operands[i]);
    if (operands.size() % 2 == 0) results.push_back(operands.back());
    else results.push_back(categoryType(ValueType::Null, Nullability::Nullable));
    auto result = common(results);
    const auto &first = results.front();
    const auto numeric = [](const SqlType &t) {
      const auto category = valueCategory(t);
      return category == ValueType::Integer || category == ValueType::Decimal;
    };
    if (c.options.extension == SqlExtension::None) {
      if (first.family == TypeFamily::Null || valueCategory(first) == ValueType::String) {
        result = {};
        result.family = TypeFamily::VarCharacter;
        result.characterSet = first.characterSet;
        result.nationalCharacter = first.nationalCharacter;
      } else if (numeric(first)) {
        // An initial numeric pair can promote the result to BINARY_FLOAT
        // or BINARY_DOUBLE even when it appears only in a search argument.
        const bool numericPair = numeric(operands[1]);
        bool known = true;
        int floatBits = 0;
        const auto &domain = numericPair ? operands : results;
        for (const auto &arg : domain) {
          if (arg.family == TypeFamily::Null) continue;
          if (!numeric(arg)) { known = false; break; }
          if (arg.family == TypeFamily::Floating)
            floatBits = std::max(floatBits, arg.bits.value_or(0));
        }
        if (known) {
          result = {};
          result.family = floatBits ? TypeFamily::Floating : TypeFamily::Decimal;
          if (floatBits) result.bits = floatBits;
        } else result = {};
      }
    }
    result.nullability = combined(results);
    if (const auto proof = literalDecode(c.model.sourceProfile(), q, e))
      result.nullability = proof->resultIsNull ? Nullability::Nullable : Nullability::NotNull;
    return result;
  }

void TypeInferenceEngine::checkPostgresExtremum(const ModelSelect &q, const ModelExpression &e,
                             const std::vector<SqlType> &operands) {
    if (!postgresCatalogOperatorsFirst(q.context)) return;
    // commonResult handles scalar categories. Keep records and arrays
    // distinct, even when the element type also has a scalar ordering.
    const SqlType *array = nullptr;
    bool row = false, scalar = false;
    for (std::size_t i = 0; i < operands.size(); ++i) {
      const auto &arg = operands[i];
      const auto &expr = q.expressions.at(e.operands.at(i));
      if (postgresNativeType(arg, "json")) {
        c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
                 "PostgreSQL json has no native ordering for GREATEST or LEAST");
        return;
      }
      if (expr.kind == ExprKind::Row) row = true;
      else if (arg.arrayDimensions && arg.opaqueName.empty()) {
        if (array && pgDifferentArrayElements(*array, arg)) {
          c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
                   "GREATEST and LEAST require compatible array element types");
          return;
        }
        array = &arg;
      } else if (knownPgCategory(arg) || postgresNativeType(arg, "jsonb")) scalar = true;
      if ((row && (array || scalar)) || (array && scalar)) {
        c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
                 "GREATEST and LEAST cannot mix scalar, row and array arguments");
        return;
      }
    }
  }
SqlType TypeInferenceEngine::postgresNullIf(const ModelSelect &q, const ModelExpression &e,
                         const std::vector<SqlType> &operands) {
    if (operands.size() != 2 || !postgresCatalogOperatorsFirst(q.context)) return {};
    const auto &left = operands.front(), &right = operands.back();
    const auto &a = q.expressions.at(e.operands.front());
    const auto &b = q.expressions.at(e.operands.back());
    const auto l = knownPgCategory(left), r = knownPgCategory(right);
    // Only reject known native domains. An unresolved column or an
    // extension-defined type can provide its own equality operator.
    if (a.kind == ExprKind::Row && b.kind == ExprKind::Row && a.operands.size() != b.operands.size()) {
      c.report(DiagnosticCode::InvalidQueryShape, b.origin, "NULLIF cannot compare rows of different widths");
      return {};
    }
    if ((l && r && l != r) ||
        (l && right.arrayDimensions && right.opaqueName.empty()) ||
        (r && left.arrayDimensions && left.opaqueName.empty()) ||
        (left.arrayDimensions && right.arrayDimensions && pgDifferentArrayElements(left, right)) ||
        (postgresNativeType(left, "json") && (postgresNativeType(right, "json") || pgUntyped(right))) ||
        (postgresNativeType(right, "json") && pgUntyped(left))) {
      c.report(DiagnosticCode::InvalidQueryShape, b.origin,
               "NULLIF requires a PostgreSQL equality operator for its two argument types");
      return {};
    }
    // Cross-width integer and floating equality preserve the left operand.
    // Integer = numeric instead coerces both inputs to numeric.
    auto result = left;
    if (pgUntyped(left) || (pgNumericRank(left) && pgNumericRank(right) && left.family != right.family))
      result = pgCommon(operands);
    if (!result.arrayDimensions && result.family == TypeFamily::VarCharacter && result.flavor.empty() &&
        (r == PgTypeCategory::Text || pgUntyped(right)))
      result = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Postgres), "text").value_or(SqlType{});
    result.nullability = Nullability::Nullable;
    if (b.kind == ExprKind::Null && (pgNumericRank(left) || l == PgTypeCategory::Boolean))
      result.nullability = left.nullability;
    return result;
  }

SqlType TypeInferenceEngine::mysqlBranchType(const ModelSelect &q, const ModelExpression &e,
                          const std::vector<SqlType> &arms) {
    auto result = common(arms);
    if (!dialectTypeTraits(c.dialect).supportsMySqlNativeJson || arms.size() < 2) return result;
    int whole = 0, scale = 0, signedBits = 0, unsignedBits = 0;
    bool predicateArm = false, numberArm = false;
    bool widthsKnown = true;
    bool numeric = true, decimal = false, floating = false, shapeKnown = true;
    bool binary = false, string = false, onlyTextOrNumbers = true, lengthKnown = true;
    std::uint64_t width = 0;
    const SqlType *first = nullptr;
    std::string explicitCollation;
    bool sameEncoding = true;
    std::size_t typed = 0;
    for (std::size_t i = 0; i < arms.size(); ++i) {
      const auto &arm = arms[i];
      if (arm.family == TypeFamily::Null) continue;
      ++typed;
      const auto id = resultArm(e, i, arms.size());
      const auto &expr = q.expressions.at(id);
      if (c.options.extension == SqlExtension::None && mysqlPredicateNumber(expr, arm)) {
        predicateArm = true;
        signedBits = 64;
        whole = std::max(whole, 1);
        continue;
      }
      if (mysqlArithmeticNumeric(arm)) {
        numberArm = true;
        floating |= arm.family == TypeFamily::Floating;
        decimal |= arm.family == TypeFamily::Decimal;
        if (arm.family == TypeFamily::Integer && (!arm.unsignedInteger || !arm.bits)) widthsKnown = false;
        if (arm.family == TypeFamily::Integer && arm.unsignedInteger && arm.bits) {
          auto &bits = *arm.unsignedInteger ? unsignedBits : signedBits;
          bits = std::max(bits, *arm.bits);
        }
        if (const auto shape = mysqlExactShape(q, id, arm)) {
          whole = std::max(whole, shape->first - shape->second);
          scale = std::max(scale, shape->second);
        } else shapeKnown = false;
        continue;
      }
      numeric = false;
      if (arm.arrayDimensions || !arm.opaqueName.empty() ||
          (arm.family != TypeFamily::String && arm.family != TypeFamily::VarCharacter &&
           arm.family != TypeFamily::Character && arm.family != TypeFamily::VarBinary)) {
        onlyTextOrNumbers = false;
        continue;
      }
      string = true;
      binary |= arm.family == TypeFamily::VarBinary;
      if (expr.kind == ExprKind::Collate && expr.name.size() == 1) {
        auto collation = asciiUpper(expr.name.front());
        if (collation.compare(0, 8, "UTF8MB3_") == 0) collation.replace(0, 8, "UTF8_");
        if (!explicitCollation.empty() && explicitCollation != collation) {
          c.report(DiagnosticCode::InvalidQueryShape, expr.origin,
                   "MySQL conditional results have conflicting explicit COLLATE clauses");
          return {};
        }
        explicitCollation = std::move(collation);
      }
      if (!first) first = &arm;
      sameEncoding &= arm.characterSet == first->characterSet && arm.collation == first->collation &&
                      arm.lengthUnit == first->lengthUnit && arm.family == first->family &&
                      arm.flavor == first->flavor;
      if (arm.length) width = std::max(width, *arm.length);
      else lengthKnown = false;
    }
    // Keep a pure boolean CASE boolean. A numeric alternative forces the
    // predicate into integer context, including IF/IFNULL inside SUM.
    if (typed < 2 || (predicateArm && (!numeric || !numberArm))) return result;
    // Do not guess the collation, encoding or byte width of a coercion.
    if (string && onlyTextOrNumbers) {
      if (result.family == TypeFamily::Unknown || !sameEncoding)
        return binary ? result : categoryType(ValueType::String, combined(arms));
      if (lengthKnown) result.length = width;
    }
    if (!numeric) return result;
    if (floating) {
      if (result.family == TypeFamily::Floating) return result;
      result = {};
      result.family = TypeFamily::Floating;
      result.bits = 64;
    } else if (decimal || (signedBits && unsignedBits == 64)) {
      result = {};
      result.family = TypeFamily::Decimal;
      result.unsignedInteger = false;
      if (shapeKnown && whole + scale <= mysqlMaxPrecision) {
        result.precision = whole + scale;
        result.scale = scale;
      }
    } else if (predicateArm) {
      // An unsigned BIGINT was already handled in the DECIMAL branch.
      result = categoryType(ValueType::Integer);
      if (widthsKnown) {
        result.bits = 64;
        result.unsignedInteger = false;
      }
    } else if (widthsKnown && signedBits && unsignedBits) {
      result.unsignedInteger = false;
      result.bits = signedBits;
      if (unsignedBits >= signedBits) {
        result.bits.reset();
        for (int bits : {16, 24, 32, 64})
          if (bits > unsignedBits) { result.bits = bits; break; }
      }
    } else if (widthsKnown && result.unsignedInteger && (signedBits || unsignedBits)) {
      result.bits = std::max(signedBits, unsignedBits);
    }
    result.nullability = combined(arms);
    return result;
  }

SqlType TypeInferenceEngine::commonResult(const std::vector<SqlType> &types,
                       std::optional<SourceRange> conflict) {
    if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem) return trinoCommonTypes(types, 0);
    if (!dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres)) return common(types);
    if (conflict) {
      std::optional<PgTypeCategory> category;
      for (const auto &type : types) {
        const auto known = knownPgCategory(type);
        if (!known) continue;
        if (category && *category != *known) {
          c.report(DiagnosticCode::InvalidQueryShape, *conflict,
                   "expression combines incompatible PostgreSQL type categories");
          return {};
        }
        category = known;
      }
    }
    return pgCommon(types);
  }

SqlType TypeInferenceEngine::timeZoneType(const ModelStatement &query, const ModelExpression &call,
                       const std::vector<SqlType> &operands) {
    const bool postgres = dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres);
    const bool duckDb = c.options.extension == SqlExtension::DuckDb;
    const bool cockroach = c.options.extension == SqlExtension::CockroachDb;
    const bool openGauss = c.options.extension == SqlExtension::OpenGauss;
    const bool sqlServer = dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer);
    const bool h2 = dialectTypeTraits(c.dialect).usesUtf16CharLength;
    const bool firebird = dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird);
    const auto &input = operands.front();
    const auto character = [](TypeFamily family) {
      return family == TypeFamily::String || family == TypeFamily::Character || family == TypeFamily::VarCharacter;
    };
    const auto numeric = [](TypeFamily family) {
      return family == TypeFamily::Integer || family == TypeFamily::Decimal || family == TypeFamily::Numeric ||
             family == TypeFamily::Floating;
    };
    const auto known = [](const SqlType &type) {
      return type.family != TypeFamily::Unknown && type.family != TypeFamily::Null && type.opaqueName.empty();
    };
    const auto report = [&](std::size_t operand, const char *message) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(call.operands[operand]).origin, message);
    };
    const bool intervalZone = (postgres && !duckDb && !cockroach) || h2 || syntaxDialectTraits(c.dialect).isTrino;
    if (operands.size() == 2) {
      const auto &zone = operands.back();
      const bool valid = (character(zone.family) && !(sqlServer && (zone.flavor == "TEXT" || zone.flavor == "NTEXT")) &&
                            !(h2 && (zone.flavor == "CLOB" || zone.flavor == "NCLOB"))) ||
                         (firebird && (zone.family == TypeFamily::Binary || zone.family == TypeFamily::VarBinary)) ||
                         (intervalZone && zone.family == TypeFamily::Interval &&
                            (!h2 || (zone.intervalLeading != IntervalField::Year && zone.intervalLeading != IntervalField::Month))) ||
                         ((openGauss || h2) && numeric(zone.family));
      if (zone.arrayDimensions || (known(zone) && !valid)) {
        report(1, openGauss ? "openGauss AT TIME ZONE requires a character or numeric zone, or an interval offset" :
                  h2 ? "H2 AT TIME ZONE requires a character or numeric zone, or a day-time interval" :
                  firebird ? "Firebird AT TIME ZONE requires a value convertible to an ASCII time zone string" :
                  intervalZone ? "AT TIME ZONE requires a character zone or an interval offset" :
                                 "AT TIME ZONE requires a character zone expression");
        return {};
      }
      const auto &zoneExpression = query.expressions.at(call.operands.back());
      if (firebird && zoneExpression.kind == ExprKind::String) {
        if (const auto error = firebirdTimeZoneError(zoneExpression.value); !error.empty()) {
          c.report(DiagnosticCode::InvalidQueryShape, zoneExpression.origin, std::string(error));
          return {};
        }
      }
      if (duckDb && zoneExpression.kind == ExprKind::String &&
          zoneExpression.value.find_first_of("0123456789") != std::string::npos &&
          zoneExpression.value.find_first_not_of("0123456789:+- \t") == std::string::npos) {
        report(1, "DuckDB AT TIME ZONE requires a named zone rather than a numeric UTC offset");
        return {};
      }
    }
    if (h2 || firebird) {
      if (input.arrayDimensions || input.family == TypeFamily::Null ||
          (known(input) && input.family != TypeFamily::Time && input.family != TypeFamily::Timestamp)) {
        report(0, firebird ? "Firebird AT TIME ZONE and AT LOCAL require a TIME or TIMESTAMP value" :
                             "H2 AT TIME ZONE and AT LOCAL require a TIME or TIMESTAMP value");
        return {};
      }
      if (input.family != TypeFamily::Time && input.family != TypeFamily::Timestamp) return {};
      auto result = input;
      result.timeZone = TimeZoneKind::With;
      if (firebird) result.precision = 4;
      result.nullability = combined(operands);
      return result;
    }
    if (cockroach && std::any_of(operands.begin(), operands.end(), [](const auto &operand) {
          return operand.family == TypeFamily::Null;
        })) return categoryType(ValueType::Null);
    const bool cockroachString = cockroach && character(input.family);
    const bool openGaussDate = openGauss && input.family == TypeFamily::Date;
    const bool openGaussString = openGauss && character(input.family);
    const bool openGaussNumeric = openGauss && input.family != TypeFamily::Floating && numeric(input.family) &&
        (!c.options.openGaussMode || isMySqlOpenGaussMode(*c.options.openGaussMode));
    const bool postgresPreferred = postgres && !duckDb && (input.flavor == "untyped-string-literal" || cockroachString ||
        (!cockroach && ((!openGauss && input.family == TypeFamily::Date) || input.family == TypeFamily::Null)));
    if (duckDb && input.flavor == "untyped-string-literal") {
      report(0, "DuckDB AT TIME ZONE requires an explicit timestamp or time-with-time-zone type for this literal");
      return {};
    }
    const bool validInput = (input.family == TypeFamily::Timestamp && input.flavor != "oracle-date") ||
                            (postgres && input.family == TypeFamily::Time && (!duckDb || input.timeZone != TimeZoneKind::Without)) ||
                            postgresPreferred || openGaussDate || openGaussString || openGaussNumeric ||
                            (duckDb && (input.family == TypeFamily::Date || input.family == TypeFamily::Null));
    if (input.arrayDimensions || (known(input) && !validInput)) {
      report(0, duckDb ? "DuckDB time zone conversion requires a date, timestamp or time with time zone" :
                cockroach ? "CockroachDB time zone conversion requires a timestamp, time or timestamp string" :
                openGauss ? "time zone conversion has no matching operand type in this openGauss compatibility mode" :
                postgres ? "time zone conversion requires a PostgreSQL-compatible date, time or timestamp" :
                sqlServer ? "AT TIME ZONE requires smalldatetime, datetime, datetime2 or datetimeoffset" :
                            "Oracle time zone conversion requires a TIMESTAMP value");
      return {};
    }
    SqlType result;
    if (postgres) {
      if (!validInput) return {};
      result.family = input.family == TypeFamily::Time || (duckDb && input.family == TypeFamily::Null)
                          ? TypeFamily::Time : TypeFamily::Timestamp;
      if (result.family == TypeFamily::Time) result.timeZone = TimeZoneKind::With;
      else if (openGaussDate) {
        // Mode A's DATE spelling maps to timestamp without time zone, but
        // CURRENT_DATE still returns the actual calendar-date type.
        const auto &value = query.expressions.at(call.operands.front());
        if (value.kind == ExprKind::Call && value.name.size() == 1 && asciiUpper(value.name.front()) == "CURRENT_DATE")
          result.timeZone = TimeZoneKind::Without;
        else if (c.options.openGaussMode == OpenGaussMode::Oracle) {
          if (value.kind == ExprKind::TypedLiteral || value.kind == ExprKind::Cast)
            result.timeZone = TimeZoneKind::With;
        } else if (c.options.openGaussMode) {
          result.timeZone = TimeZoneKind::Without;
        }
      } else if (postgresPreferred || input.timeZone == TimeZoneKind::With || openGaussNumeric)
        result.timeZone = TimeZoneKind::Without;
      else if (input.timeZone == TimeZoneKind::Without || openGaussString || (duckDb && input.family == TypeFamily::Date))
        result.timeZone = TimeZoneKind::With;
    } else {
      result.family = TypeFamily::Timestamp;
      result.timeZone = TimeZoneKind::With;
      result.precision = input.precision;
      if (sqlServer && (validInput || input.family == TypeFamily::Null))
        result.precision = input.flavor == "smalldatetime" ? 0 : input.flavor == "datetime" ? 3 :
                           input.precision.value_or(7);
      if (!sqlServer && input.family == TypeFamily::Null) result.precision = 1;
    }
    result.nullability = sqlServer ? Nullability::Nullable : combined(operands);
    return result;
  }
SqlType TypeInferenceEngine::mySqlUtcCastType(const ModelStatement &query, const ModelExpression &call, const SqlType &input) {
    const auto &value = query.expressions.at(call.operands.front());
    const bool timestampLiteral = value.kind == ExprKind::TypedLiteral && value.castType &&
        value.castType->name.size() == 1 && asciiUpper(value.castType->name.front()) == "TIMESTAMP";
    const auto knownNonTimestamp = input.family != TypeFamily::Unknown && input.family != TypeFamily::Null &&
        input.opaqueName.empty() && (input.family != TypeFamily::Timestamp || !input.flavor.empty());
    if (input.arrayDimensions || (knownNonTimestamp && !timestampLiteral))
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "MySQL UTC CAST requires a TIMESTAMP value");
    const auto resolved = resolveDeclaredType(*call.castType, c.model.sourceProfile(), TypeUse::Cast);
    if (!resolved.error.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, call.castType->origin, resolved.error);
      return {};
    }
    auto type = resolved.type;
    type.precision = type.precision.value_or(0);
    type.nullability = input.nullability;
    return type;
  }

void TypeInferenceEngine::inferCallExpression(
    const ModelStatement &q, ModelExpression &e,
    std::vector<SqlType> &operands, SqlType &type) {
  auto child = [&](std::size_t index) { return index < operands.size() ? operands[index] : SqlType{}; };
  do {
      if (e.sqlServerOrEmpty().triggerTest) {
        type.family = e.sqlServerOrEmpty().triggerTest->column ? TypeFamily::Boolean : TypeFamily::VarBinary;
        break;
      }
      if (e.dialectOrEmpty().h2IncomingValue) {
        type = child(0);
        break;
      }
      if (e.oracleOrEmpty().macroOperand) break;
      if (dialectTypeTraits(c.dialect).hasSparkSqlTypeSystem)
        if (auto construct = sparkConstructedType(q, e, operands, &c)) {
          type = std::move(*construct);
          break;
        }
      if (dialectTypeTraits(c.dialect).hasTdengineKeywordArgs && e.value == "KEYWORD" && e.name.size() == 1) {
        const auto &name = e.name.front();
        if (name == "_WSTART" || name == "_WEND") {
          type.family = TypeFamily::Timestamp;
          type.timeZone = TimeZoneKind::Without;
          break;
        }
        if (name == "_WDURATION") {
          type.family = TypeFamily::Integer;
          type.bits = 64;
          break;
        }
      }
      if (isDataFusionSql(c.dialect) && e.name.size() == 1 && operands.size() >= 2) {
        const auto name = asciiUpper(e.name.front());
        if (name == "DATE_BIN" || (name == "DATE_BIN_GAPFILL" && dialectTypeTraits(c.dialect).hasInfluxDb3Gapfill)) {
          type = child(1);
          if (type.family == TypeFamily::Unknown || type.family == TypeFamily::String) {
            type = {};
            type.family = TypeFamily::Timestamp;
            type.precision = 9;
          }
          break;
        }
        if (dialectTypeTraits(c.dialect).hasInfluxDb3Gapfill && operands.size() == 2 &&
            (name == "SELECTOR_FIRST" || name == "SELECTOR_LAST" ||
             name == "SELECTOR_MIN" || name == "SELECTOR_MAX")) {
          auto time = child(1);
          if (time.family == TypeFamily::Unknown) {
            time.family = TypeFamily::Timestamp;
            time.precision = 9;
          } else if (time.family != TypeFamily::Timestamp && time.family != TypeFamily::Null) {
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "InfluxDB selector time argument must be a timestamp");
          }
          auto row = std::make_shared<StructuredSqlType>();
          row->kind = StructuredTypeKind::Row;
          row->names = {"time", "value"};
          row->fields = {std::move(time), child(0)};
          type.structured = std::move(row);
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (dialectTypeTraits(c.dialect).hasTeradataKeywordArgs && e.value == "KEYWORD" && e.name.size() == 1 &&
          asciiUpper(e.name.front()) == "SAMPLEID") {
        type.family = TypeFamily::Integer;
        type.nullability = Nullability::NotNull;
        break;
      }
      if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem && e.value == "KEYWORD" && e.name.size() == 1 &&
          (e.name.front() == "CURRENT_PATH" || e.name.front() == "CURRENT_SCHEMA" || e.name.front() == "CURRENT_CATALOG")) {
        type.family = TypeFamily::VarCharacter;
        type.nullability = e.name.front() == "CURRENT_PATH" ? Nullability::NotNull : Nullability::Nullable;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird) && e.value == "KEYWORD" && e.name.size() == 2 &&
          e.name.front() == "RDB$ERROR")
        if (const auto *field = firebirdErrorField(e.name.back())) {
          type = firebirdErrorType(*field);
          break;
        }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird) && e.value == "KEYWORD" && e.name.size() == 1)
        if (const auto *value = firebirdContextVariable(e.name.front())) {
          type = firebirdContextType(*value);
          break;
        }
      if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem && trinoMapConstructor(e)) {
        if (!operands.empty() && operands.size() != 2) {
          c.report(DiagnosticCode::RoutineArgumentCount, e.origin,
                   "Trino MAP accepts no arguments or two arrays");
          break;
        }
        auto map = std::make_shared<StructuredSqlType>();
        map->kind = StructuredTypeKind::Map;
        for (auto item : operands) {
          if (item.arrayDimensions) --item.arrayDimensions;
          else {
            if (item.family != TypeFamily::Unknown && item.family != TypeFamily::Null)
              c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                       "Trino MAP requires arrays of keys and values");
            item = {};
          }
          map->fields.push_back(std::move(item));
        }
        map->fields.resize(2);
        type.structured = std::move(map);
        type.nullability = Nullability::NotNull;
        break;
      }
      if (e.postgresOrEmpty().openGaussIncomingValue) {
        type = child(0);
        break;
      }
      if (e.mysqlOrEmpty().fullText) {
        type.family = TypeFamily::Floating;
        type.bits = 64;
        break;
      }
      if (c.options.extension == SqlExtension::ClickHouse && e.argumentCount() && !e.name.empty() &&
          q.expressions.at(e.operands.front()).duckDbOrEmpty().lambda) {
        if (const auto *function = clickHouseArrayFunction(e.name.back()))
          type = clickHouseArrayType(q, e, operands, function->result);
        break;
      }
      if (c.options.extension == SqlExtension::DuckDb && e.argumentCount() >= 2 &&
          q.expressions.at(e.operands[1]).duckDbOrEmpty().lambda) {
        if (const auto function = duckDbLambdaFunction(e.name)) {
          using Kind = DuckDbLambdaFunction;
          type = child(0);
          if (*function == Kind::Transform) {
            type = child(1);
            ++type.arrayDimensions;
          } else if (*function == Kind::Reduce) {
            if (type.arrayDimensions) --type.arrayDimensions;
            if (e.operands.size() == 3) type = common({type, child(2)});
          }
          type.nullability = combined({child(0)});
          break;
        }
      }
      if (e.postgresOrEmpty().json) {
        if (e.castType) {
          const auto resolved = resolveDeclaredType(*e.castType, c.dialect, TypeUse::Cast);
          if (resolved.error.empty()) type = resolved.type;
          else c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, resolved.error);
        } else {
          switch (e.postgresOrEmpty().json->function) {
          case PostgresJsonFunction::Exists: type.family = TypeFamily::Boolean; break;
          case PostgresJsonFunction::Value: type.family = TypeFamily::String; break;
          case PostgresJsonFunction::Query: type.opaqueName = {"jsonb"}; break;
          }
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      const auto op=builtinOperator(c.model.sourceProfile(q),e.name,e.nameQuoted,e.argumentCount());
      if (op && syntaxDialectTraits(c.model.sourceProfile(q)).isNativeOracle && !e.routineResolved &&
          !e.oracleOrEmpty().macroExpansion && !e.oracleOrEmpty().collectionSubscript &&
          (op->name == "TO_DATE" || op->name == "TO_TIMESTAMP")) {
        type = {};
        type.family = TypeFamily::Timestamp;
        if (op->name == "TO_DATE") type.flavor = "oracle-date";
        else type.timeZone = TimeZoneKind::Without;
        type.nullability = combined(operands);
        break;
      }
      if (op && syntaxDialectTraits(c.model.sourceProfile(q)).isNativeOracle &&
          (oracleRounding(op->name) || oracleMonthFunction(op->name)) &&
          !e.routineResolved && !e.oracleOrEmpty().macroExpansion && !e.oracleOrEmpty().collectionSubscript &&
          operands.size() >= op->minArguments && operands.size() <= op->maxArguments) {
        type = oracleCalendarType(c, q, e, operands, op->name);
        if (type.nullability == Nullability::Unknown) type.nullability = combined(operands);
        break;
      }
      if (op && syntaxDialectTraits(c.model.sourceProfile(q)).isNativePostgres &&
          postgresCalendarFunction(op->name) && postgresCalendarCall(q, e)) {
        type = postgresCalendarType(c, q, e, operands);
        type.nullability = combined(operands);
        if (postgresCalendarInteger(c.model, q, e)) type.nullability = Nullability::NotNull;
        // A timezone-free argument does not consult the session time zone,
        // except for DATE_TRUNC(date) and implicit promotion to timestamptz.
        e.routineVolatility = FunctionVolatility::Unknown;
        if (operands.size() == 2) {
          const auto &input = operands[1];
          if ((input.family == TypeFamily::Timestamp && input.timeZone == TimeZoneKind::With) ||
              (input.family == TypeFamily::Date && op->name == "DATE_TRUNC"))
            e.routineVolatility = FunctionVolatility::Stable;
          else if (input.family == TypeFamily::Date || input.family == TypeFamily::Time ||
                   input.family == TypeFamily::Interval ||
                   (input.family == TypeFamily::Timestamp && input.timeZone == TimeZoneKind::Without))
            e.routineVolatility = FunctionVolatility::Immutable;
        } else if (operands.size() == 3 && op->name == "DATE_TRUNC") {
          if (operands[1].family == TypeFamily::Date || operands[1].timeZone == TimeZoneKind::Without ||
              !c.options.postgresAtLeast(16))
            e.routineVolatility = FunctionVolatility::Stable;
          else if (operands[1].timeZone == TimeZoneKind::With && c.options.postgresMajor)
            e.routineVolatility = FunctionVolatility::Immutable;
        } else if (operands.size() == 3 && op->name == "DATE_BIN") {
          const auto promoted = [](const SqlType &t) {
            return t.family == TypeFamily::Date ||
                   (t.family == TypeFamily::Timestamp && t.timeZone == TimeZoneKind::Without);
          };
          e.routineVolatility = type.timeZone == TimeZoneKind::With && (promoted(operands[1]) || promoted(operands[2]))
              ? FunctionVolatility::Stable : FunctionVolatility::Immutable;
        }
        break;
      }
      if (op && syntaxDialectTraits(c.model.sourceProfile(q)).isNativeMySql && !e.routineResolved &&
          mySqlDateFunction(op->name) && operands.size() == op->minArguments) {
        for (auto id : e.operands) {
          const auto &arg = q.expressions.at(id);
          if (arg.kind == ExprKind::Row)
            c.report(DiagnosticCode::InvalidQueryShape, arg.origin, op->name + " requires scalar expressions");
        }
        if (op->name == "TIMESTAMPADD") {
          const auto unit = mySqlDatePart(q.expressions.at(e.operands.front()).value);
          type = mySqlTimestampAddType(unit, operands[1], operands[2]);
          if (type.family == TypeFamily::Date && mySqlCalendarDate(c.model, q, e))
            type.nullability = Nullability::NotNull;
        } else {
          type = {};
          type.family = TypeFamily::Integer;
          type.bits = 64;
          type.unsignedInteger = false;
          type.nullability = mySqlCalendarInteger(c.model, q, e) ? Nullability::NotNull : Nullability::Nullable;
        }
        break;
      }
      if (op && syntaxDialectTraits(c.model.sourceProfile(q)).isNativeSqlServer && !e.routineResolved) {
        if (const auto *json = sqlServerJsonScalar(op->name)) {
          type = sqlServerJsonScalarType(c, q, e, *json, operands);
          e.type = valueCategory(type);
          break;
        }
        if (const auto *fn = sqlServerConstructor(op->name)) {
          type = sqlServerConstructorType(c, q, e, *fn, operands);
          break;
        }
      }
      if (op && dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && c.options.extension == SqlExtension::None &&
          !e.routineResolved && sqlServerDateFunction(op->name) && operands.size() == op->minArguments) {
        const auto &name = op->name;
        const auto unit = sqlServerDatePart(q.expressions.at(e.operands.front()).value, name);
        const bool add = name == "DATEADD", trunc = name == "DATETRUNC";
        const bool clock = unit == "HOUR" || unit == "MINUTE" || unit == "SECOND" ||
                           unit == "MILLISECOND" || unit == "MICROSECOND" || unit == "NANOSECOND";
        const auto &source = operands.back();
        const auto &argument = q.expressions.at(e.operands.back());
        if (add) {
          const auto &offset = operands[1];
          const auto range = q.expressions.at(e.operands[1]).origin;
          if (offset.family == TypeFamily::Date || offset.family == TypeFamily::Timestamp ||
              offset.family == TypeFamily::Time || offset.family == TypeFamily::Interval)
            c.report(DiagnosticCode::InvalidQueryShape, range, "DATEADD offset must be numeric");
          const auto addition = sqlServerDateAdd(c.model, q, e, c.options.sqlServerAtLeast(17));
          if (addition.error)
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[addition.argument]).origin,
                     addition.error);
        }
        type = {};
        if (add || trunc) {
          if (source.family == TypeFamily::Time || source.family == TypeFamily::Date ||
              source.family == TypeFamily::Timestamp) type = source;
          else if (argument.kind == ExprKind::String) {
            type.family = TypeFamily::Timestamp;
            type.timeZone = TimeZoneKind::Without;
            if (trunc) type.precision = 7;
            else type.flavor = "datetime";
          }
        } else if (name == "DATENAME") {
          type.family = TypeFamily::VarCharacter;
          type.nationalCharacter = true;
        } else {
          type.family = TypeFamily::Integer;
          type.bits = name == "DATEDIFF_BIG" ? 64 : 32;
          type.unsignedInteger = false;
        }
        if (name != "DATEDIFF" && name != "DATEDIFF_BIG") {
          const auto location = q.expressions.at(e.operands.front()).origin;
          if ((source.family == TypeFamily::Date && clock) ||
              (source.family == TypeFamily::Time && !clock && unit != "TZOFFSET"))
            c.report(DiagnosticCode::InvalidQueryShape, location, name + " date part not supported for this type");
          const int required = unit == "MICROSECOND" ? 6 : unit == "MILLISECOND" ? 3 : 0;
          if ((add || trunc) && (type.flavor == "datetime" || type.flavor == "smalldatetime") &&
              (unit == "MICROSECOND" || unit == "NANOSECOND"))
            c.report(DiagnosticCode::InvalidQueryShape, location, name + " date part is finer than " + type.flavor);
          else if (trunc && type.precision && *type.precision < required)
            c.report(DiagnosticCode::InvalidQueryShape, location, "DATETRUNC requires fractional precision of at least " +
                     std::to_string(required));
        }
        type.nullability = combined(operands);
        for (const auto &input : operands)
          if (input.family == TypeFamily::Null) type.nullability = Nullability::Nullable;
        break;
      }
      if (op && isDorisGrammar(op->nativeProfile) && !e.routineResolved &&
          detail::dorisCollectionFunction(op->name)) {
        if (op->name == "ELEMENT_AT" || op->name == "STRUCT_ELEMENT")
          type = detail::dorisLookup(c, q, e, operands, op->name == "STRUCT_ELEMENT");
        else
          type = detail::dorisConstructor(c, q, e, operands, op->name, common);
        e.type = valueCategory(type);
        break;
      }
      if (op && op->nativeProfile == SqlExtension::Dameng && !e.routineResolved &&
          damengDateFunction(op->name)) {
        const bool shift = damengDateShift(op->name);
        const bool addition = op->name == "DATEADD" || op->name == "TIMESTAMPADD" || shift;
        const bool implicitDays = op->name == "DATEDIFF" && operands.size() == 2;
        const bool dateFirst = op->name == "DATE_PART" && operands.size() == 2 &&
            q.expressions.at(e.operands.back()).kind == ExprKind::DatePart;
        const auto start = implicitDays || dateFirst || shift ? 0u : 1u;
        type = {};
        bool nullInput = false;
        for (std::size_t i = start; i < operands.size() - dateFirst; ++i) {
          const auto &input = operands[i];
          const auto &argument = q.expressions.at(e.operands.at(i));
          nullInput |= input.family == TypeFamily::Null;
          const bool offset = addition && i == 1;
          const bool temporal = input.family == TypeFamily::Date || input.family == TypeFamily::Time ||
                                input.family == TypeFamily::Timestamp;
          if (input.arrayDimensions || argument.kind == ExprKind::Row || input.family == TypeFamily::Boolean ||
              input.family == TypeFamily::Interval || input.family == TypeFamily::Bytes ||
              (offset && temporal) || (shift && !offset && input.family == TypeFamily::Time))
            c.report(DiagnosticCode::InvalidQueryShape, argument.origin, "DM8 " + op->name +
                     (offset ? " expects a numeric offset" : shift ? " expects a date or timestamp" :
                      " expects a scalar date or time"));
        }
        if (shift && operands.size() == 2) {
          // ADD_MONTHS(timestamp, n) depends on COMPATIBLE_MODE and
          // ORA_DATE_FMT. No single type is safe without session metadata.
          if (op->name != "ADD_MONTHS" || operands.front().family == TypeFamily::Date)
            type.family = TypeFamily::Date;
        } else if (addition && operands.size() == 3) {
          const auto &source = operands.back();
          if (source.family == TypeFamily::Time && op->name == "DATEADD") type.family = TypeFamily::Time;
          else if (source.family == TypeFamily::Date || source.family == TypeFamily::Timestamp ||
                   source.family == TypeFamily::String || source.family == TypeFamily::VarCharacter ||
                   source.family == TypeFamily::Character)
            type.family = TypeFamily::Timestamp;
          if (type.family != TypeFamily::Unknown) {
            type.timeZone = TimeZoneKind::Without;
            type.precision = 6;
          }
        } else if (!addition) {
          type.family = TypeFamily::Integer;
          type.bits = op->name == "BIGDATEDIFF" ? 64 : 32;
          type.unsignedInteger = false;
          if (type.bits == 32 && (op->name == "TIMESTAMPDIFF" || op->name == "DATEDIFF")) {
            if (const auto distance = damengDistance(c.model, q, e);
                distance && (*distance < -2147483648LL || *distance > 2147483647LL))
              c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                       "DM8 " + op->name + " result overflows a signed 32-bit integer");
          }
        }
        type.nullability = nullInput ? Nullability::Nullable : combined(operands);
        break;
      }
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength && op && !e.routineResolved && op->name == "ARRAY_SLICE" &&
          operands.size() == 3) {
        type = operands.front();
        if (!type.arrayDimensions && type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "H2 ARRAY_SLICE requires an array");
        type.nullability = Nullability::Nullable;
        e.routineVolatility = op->volatility;
        break;
      }
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength && op && op->name == "ROWNUM" && !e.routineResolved && op->nativeResult) {
        type = *op->nativeResult;
        type.nullability = Nullability::NotNull;
        e.routineVolatility = op->volatility;
        break;
      }
      if (op && op->nativeProfile == SqlExtension::TimescaleDb && !e.routineResolved &&
          e.name.size() == 1 && e.argumentCount() == 2 &&
          std::none_of(e.operands.begin(), e.operands.end(), [&](const auto id) {
            return q.expressions.at(id).kind == ExprKind::NamedArgument;
          })) {
        const auto &width = child(0);
        const auto &axis = child(1);
        const auto &widthExpression = q.expressions.at(e.operands.front());
        const bool unknownWidth = width.family == TypeFamily::Unknown || width.family == TypeFamily::Null ||
            widthExpression.kind == ExprKind::String;
        const bool timeAxis = axis.family == TypeFamily::Date || axis.family == TypeFamily::Timestamp;
        const bool integerAxis = axis.family == TypeFamily::Integer;
        if (!axis.arrayDimensions && !width.arrayDimensions &&
            ((timeAxis && (unknownWidth || width.family == TypeFamily::Interval)) ||
             (integerAxis && (unknownWidth || width.family == TypeFamily::Integer)))) {
          type = axis;
          if (integerAxis && width.family == TypeFamily::Integer && width.bits > axis.bits)
            type.bits = width.bits;
          if (width.nullability != Nullability::NotNull) type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (op && op->nativeResult && (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog") &&
          (e.name.size() == 2 || postgresCatalogOperatorsFirst(q.context))) {
        if (dialectTypeTraits(c.dialect).hasSnowflakeTypeSystem)
          validateSnowflakeSemiStructuredCall(c, q, e, op->name, operands);
        if (op->nativeProfile == SqlExtension::Redshift)
          validateRedshiftSuperCall(c, q, e, op->name, operands);
        if (op->nativeParameters) {
          const auto &parameters = *op->nativeParameters;
          for (std::size_t arg = 0; arg < std::min(parameters.size(), operands.size()); ++arg) {
            const auto &value = operands[arg];
            const auto actual = knownPgCategory(value);
            const auto expected = knownPgCategory(parameters[arg]);
            auto id = e.operands[arg];
            if (q.expressions.at(id).kind == ExprKind::NamedArgument)
              id = q.expressions.at(id).operands.front();
            const bool untypedString = q.expressions.at(id).kind == ExprKind::String;
            const bool incompatibleOid = postgresNativeType(parameters[arg], "oid") &&
                actual && value.family != TypeFamily::Integer && !untypedString;
            const bool incompatibleUuid = op->nativeProfile == SqlExtension::CockroachDb &&
                !untypedString && ((postgresNativeType(parameters[arg], "uuid") && (actual || pgJsonType(value))) ||
                                   (expected && postgresNativeType(value, "uuid")));
            const bool gaussInstrCast = op->nativeProfile == SqlExtension::OpenGauss && op->name == "INSTR" &&
                ((actual == PgTypeCategory::Numeric && expected == PgTypeCategory::Text) ||
                 (actual == PgTypeCategory::Boolean && expected == PgTypeCategory::Numeric));
            // Leave unknown, user-defined and string literal coercions to the server.
            if (value.arrayDimensions || incompatibleOid || incompatibleUuid ||
                (actual && expected && actual != expected && !gaussInstrCast && !untypedString))
              c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(id).origin,
                       "argument type is incompatible with the native " + op->name + " signature");
          }
        }
        if (op->nativeProfile == SqlExtension::YugabyteDb && op->name == "YB_HASH_CODE")
          for (std::size_t arg = 0; arg < operands.size(); ++arg) {
            const auto &input = q.expressions.at(e.operands[arg]);
            if (input.kind == ExprKind::String || input.kind == ExprKind::Null)
              c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                       "YB_HASH_CODE requires a declared type for this argument");
            else if (operands[arg].arrayDimensions)
              c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                       "YB_HASH_CODE does not support array inputs");
          }
        type = *op->nativeResult;
        if (op->strict && std::any_of(operands.begin(), operands.end(), [](const auto &argument) {
              return argument.family == TypeFamily::Null || argument.nullability == Nullability::Nullable;
            }))
          type.nullability = Nullability::Nullable;
        break;
      }
      if (e.mysqlOrEmpty().jsonValue) {
        const auto &document = q.expressions.at(e.operands.front());
        const auto &path = q.expressions.at(e.operands.at(1));
        if (document.kind == ExprKind::Row || nonJsonMySqlType(child(0).family))
          c.report(DiagnosticCode::InvalidQueryShape, document.origin, "JSON_VALUE expects a JSON document or JSON text");
        else if (document.kind == ExprKind::String && !possibleJsonLiteral(document.value, true))
          c.report(DiagnosticCode::InvalidQueryShape, document.origin, "invalid JSON_VALUE document literal");
        if (asciiUpper(e.mysqlOrEmpty().jsonValue->pathIntroducer) == "_BINARY" || !possibleMySqlJsonPath(path.value))
          c.report(DiagnosticCode::InvalidQueryShape, path.origin, "invalid MySQL JSON_VALUE path");
        if (e.castType) {
          const auto resolved = resolveDeclaredType(*e.castType, referenceEngineDialect(CoreReferenceEngine::MySql), TypeUse::Cast);
          type = resolved.type;
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, resolved.error);
          else
            for (std::size_t i = 2; i < e.operands.size(); ++i) {
              const auto &fallback = q.expressions.at(e.operands[i]);
              if (!mySqlJsonDefaultFits(q, fallback, type))
                c.report(DiagnosticCode::InvalidQueryShape, fallback.origin,
                         "JSON_VALUE default is incompatible with the declared return type");
            }
        } else {
          type.family = TypeFamily::VarCharacter;
          type.length = 512;
          type.lengthUnit = LengthUnit::Characters;
        }
        if (type.family == TypeFamily::VarCharacter && !type.nationalCharacter.value_or(false)) {
          const auto &charset = e.mysqlOrEmpty().jsonValue->characterSet;
          type.characterSet = {charset.empty() ? "utf8mb4" : charset};
          if (asciiUpper(charset) == "BINARY") {
            type.family = TypeFamily::VarBinary;
            type.lengthUnit = LengthUnit::Bytes;
          } else if (charset.empty() && c.options.mySqlVersion &&
                     c.options.mySqlVersion->major == 8 && c.options.mySqlVersion->minor == 4) {
            type.collation = {"utf8mb4_0900_bin"};
          }
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (op && !e.routineResolved) {
        if (mySqlJsonAggregate(c.model.sourceProfile(q), op->name)) {
          type = {};
          if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson) {
            type.opaqueName = {"json"};
            if (op->name == "JSON_OBJECTAGG" && !e.operands.empty()) {
              const auto &key = q.expressions.at(e.operands.front());
              if (key.kind == ExprKind::Null)
                c.report(DiagnosticCode::InvalidQueryShape, key.origin, "JSON_OBJECTAGG key cannot be NULL");
            }
          } else {
            type.family = TypeFamily::VarCharacter;
          }
          type.nullability = Nullability::Nullable;
          e.type = valueCategory(type);
          break;
        }
        if (const auto *fn = mySqlJsonFunction(c.model.sourceProfile(q), op->name)) {
          type = mySqlJsonCallType(c, q, e, *fn, operands);
          e.type = valueCategory(type);
          break;
        }
      }
      if (jsonMembershipDialect(c.dialect) && op && !e.routineResolved &&
          (op->name == "JSON_ARRAY" || op->name == "JSON_OBJECT" || op->name == "JSON_EXTRACT")) {
        type = {};
        type.opaqueName = {"json"};
        type.nullability = op->name == "JSON_EXTRACT" ? Nullability::Nullable : Nullability::NotNull;
        break;
      }
      if (e.extraOrEmpty().aggregateInputOrder) operands.resize(e.argumentCount());
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && op && !e.routineResolved && operands.empty()) {
        const auto &name = op->name;
        if (name == "ERROR_NUMBER" || name == "ERROR_SEVERITY" ||
            name == "ERROR_STATE" || name == "ERROR_LINE") {
          type = {};
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.nullability = Nullability::Nullable;
          break;
        }
        if (name == "ERROR_MESSAGE" || name == "ERROR_PROCEDURE") {
          type = {};
          type.family = TypeFamily::VarCharacter;
          type.nationalCharacter = true;
          type.length = name == "ERROR_MESSAGE" ? 4000 : 128;
          type.lengthUnit = LengthUnit::Utf16CodeUnits;
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && op && op->name == "STRING_AGG" &&
          !e.routineResolved && operands.size() == 2) {
        const auto isCharacter = [](const SqlType &value) {
          return value.family == TypeFamily::String || value.family == TypeFamily::Character ||
                 value.family == TypeFamily::VarCharacter;
        };
        const auto national = [&](std::size_t index) -> std::optional<bool> {
          const auto &value = operands[index];
          const auto &expr = q.expressions.at(e.operands[index]);
          return expr.kind == ExprKind::String ? std::optional<bool>{expr.extraOrEmpty().unicodeString} : value.nationalCharacter;
        };
        const auto &input = operands.front();
        const auto &separator = operands.back();
        const bool text = isCharacter(input);
        auto unicode = text ? national(0) : std::optional<bool>{};
        if (!text) {
          const bool numericOrTemporal = input.family == TypeFamily::Integer || input.family == TypeFamily::Decimal ||
              input.family == TypeFamily::Numeric || input.family == TypeFamily::Floating ||
              input.family == TypeFamily::Date || input.family == TypeFamily::Time || input.family == TypeFamily::Timestamp;
          const bool money = input.opaqueName.size() == 1 &&
              (asciiUpper(input.opaqueName.front()) == "MONEY" || asciiUpper(input.opaqueName.front()) == "SMALLMONEY");
          if (numericOrTemporal || money) unicode = true;
        }
        const auto location = q.expressions.at(e.operands[1]).origin;
        if (separator.flavor == "max" || separator.flavor == "TEXT" || separator.flavor == "NTEXT")
          c.report(DiagnosticCode::InvalidQueryShape, location, "STRING_AGG separator cannot have a large-object type");
        else if (separator.arrayDimensions ||
                 (!isCharacter(separator) && separator.family != TypeFamily::Unknown && separator.family != TypeFamily::Null))
          c.report(DiagnosticCode::InvalidQueryShape, location, "STRING_AGG separator must be a character expression");
        else if (unicode == false && national(1) == true)
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "STRING_AGG with varchar input requires a non-Unicode separator");
        type = categoryType(ValueType::String, Nullability::Nullable);
        if (unicode) {
          type.family = TypeFamily::VarCharacter;
          type.nationalCharacter = unicode;
          type.lengthUnit = *unicode ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
          if (input.flavor == "max") type.flavor = "max";
          else type.length = *unicode ? 4000 : 8000;
          if (text) {
            type.collation = input.collation;
            type.characterSet = input.characterSet;
          }
        }
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && op &&
          (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
        if (usesCoreSqlGrammar(c.options.extension) && (op->name == "RANDOM" || op->name == "RANDOM_NORMAL")) {
          type = postgresRandom(q, e, op->name, operands);
          break;
        }
        if (op->name == "ARRAY_AGG" && operands.size() == 1) {
          type = commonResult({child(0)});
          if (type.family != TypeFamily::Unknown || !type.opaqueName.empty()) type.arrayDimensions = 1;
          type.nullability = Nullability::Nullable;
          break;
        }
        if (op->name == "JSON_AGG" || op->name == "JSON_OBJECT_AGG" ||
            op->name == "JSONB_AGG" || op->name == "JSONB_OBJECT_AGG" || op->name == "XMLAGG") {
          type = {};
          type.opaqueName = {op->name == "XMLAGG" ? "xml" : op->name.rfind("JSONB", 0) == 0 ? "jsonb" : "json"};
          type.nullability = Nullability::Nullable;
          break;
        }
        if (op->name == "STRING_AGG" && valueCategory(child(0)) == ValueType::Binary) {
          type = child(0);
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (e.mysqlOrEmpty().groupConcat) {
        const auto count = e.mysqlOrEmpty().groupConcat->arguments;
        bool known = true, binary = false, text = false;
        for (std::size_t i = 0; i < count; ++i) {
          const auto &arg = child(i);
          if (arg.family == TypeFamily::Null) continue;
          known &= arg.family != TypeFamily::Unknown && arg.opaqueName.empty();
          const bool bytes = arg.family == TypeFamily::Binary || arg.family == TypeFamily::VarBinary ||
                             arg.family == TypeFamily::Bytes;
          binary |= bytes;
          text |= !bytes;
        }
        type = {};
        if (known && binary != text) type.family = binary ? TypeFamily::VarBinary : TypeFamily::VarCharacter;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (dialectTypeTraits(c.dialect).supportsOracleNumber && e.oracleOrEmpty().listAgg) {
        const auto &measure = child(0);
        type = {};
        if (measure.family == TypeFamily::VarBinary && measure.flavor != "BLOB") {
          type.family = TypeFamily::VarBinary;
          type.lengthUnit = LengthUnit::Bytes;
        } else if (measure.family != TypeFamily::Unknown) {
          type.family = TypeFamily::VarCharacter;
          type.lengthUnit = LengthUnit::Bytes;
          type.nationalCharacter = false;
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && op && op->name == "ROW_TO_JSON" &&
          (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
        type = {};
        type.opaqueName = {"json"};
        type.nullability = combined(operands);
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && e.extraOrEmpty().jsonConstructor) {
        if (e.extraOrEmpty().jsonConstructor->returningJson) {
          type={};
          type.opaqueName={"json"};
        } else type=catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::SqlServer),"nvarchar(max)").value_or(SqlType{});
        type.nullability = e.extraOrEmpty().jsonConstructor->aggregate ? Nullability::Unknown : Nullability::NotNull;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && e.extraOrEmpty().withinGroup && op &&
          (sqlServerExactPercentile(op->name) || sqlServerApproxPercentile(op->name)) && operands.size() == 2) {
        const auto &order = operands.back();
        const auto opaque = order.opaqueName.size() == 1 ? asciiUpper(order.opaqueName.front()) : std::string{};
        const bool money = opaque == "MONEY" || opaque == "SMALLMONEY";
        const bool approximate = sqlServerApproxPercentile(op->name);
        const bool continuous = op->name == "PERCENTILE_CONT" || op->name == "APPROX_PERCENTILE_CONT";
        const bool numeric = order.family == TypeFamily::Integer || order.family == TypeFamily::Decimal ||
                             order.family == TypeFamily::Numeric || order.family == TypeFamily::Floating || money;
        const bool known = order.family != TypeFamily::Unknown && order.family != TypeFamily::Null;
        const bool unsortable = order.arrayDimensions || order.flavor == "TEXT" || order.flavor == "NTEXT" ||
            opaque == "XML" || opaque == "IMAGE" || opaque == "GEOGRAPHY" || opaque == "GEOMETRY";
        const auto location = q.expressions.at(e.operands.back()).origin;
        if (unsortable)
          c.report(DiagnosticCode::InvalidQueryShape, location, "SQL Server percentile ORDER BY requires a sortable type");
        else if ((approximate || continuous) && known && !numeric)
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "SQL Server continuous and approximate percentiles require a numeric ORDER BY expression");
        else if (approximate && !continuous && !money && (order.family == TypeFamily::Decimal ||
                 (order.family == TypeFamily::Floating && order.bits == 64)))
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "APPROX_PERCENTILE_DISC does not accept decimal or float(53) ordering");
        type = continuous ? catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::SqlServer), "float(53)").value_or(SqlType{}) : order;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (e.extraOrEmpty().withinGroup && op && op->requiresWithinGroup &&
          operands.size()==op->minArguments &&
          (!e.routineResolved || e.extraOrEmpty().routineSchema=="pg_catalog")) {
        const auto &key=operands.back();
        const bool percentile=op->name!="MODE";
        const bool continuous=op->name=="PERCENTILE_CONT";
        const auto numeric=[](const SqlType &input) {
          return input.family==TypeFamily::Integer || input.family==TypeFamily::Decimal ||
                 input.family==TypeFamily::Floating;
        };
        const auto error=[&](ExprId part,const char *message) {
          c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(part).origin,message);
        };
        bool fractions=false;
        if (percentile) {
          const auto &fraction=operands.front();
          fractions=fraction.arrayDimensions!=0;
          if (fraction.opaqueName.empty() && !numeric(fraction) &&
              fraction.family!=TypeFamily::Unknown && fraction.family!=TypeFamily::Null)
            error(e.operands.front(),"percentile fraction must be a numeric scalar or array");
        }
        type=key;
        if (continuous) {
          type={};
          if (key.opaqueName.empty() && !key.arrayDimensions) {
            if (key.family==TypeFamily::Interval) type.family=TypeFamily::Interval;
            else if (numeric(key) || pgUntyped(key)) {
              type.family=TypeFamily::Floating;
              type.bits=64;
            } else if (key.family!=TypeFamily::Unknown)
              error(e.operands.back(),"continuous percentile requires numeric or interval ordering");
          } else if (key.arrayDimensions)
            error(e.operands.back(),"continuous percentile ordering cannot be an array");
        } else {
          if (key.family==TypeFamily::Null || key.flavor=="untyped-string-literal")
            error(e.operands.back(),"ordered-set aggregate needs a known ordered value type; use an explicit cast");
          if (fractions && key.arrayDimensions)
            error(e.operands.back(),"array fractions require a non-array discrete ordering value");
        }
        if (fractions) type.arrayDimensions=1;
        type.length.reset();
        type.precision.reset();
        type.scale.reset();
        type.nullability=Nullability::Nullable;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && op && op->name=="UNNEST" && operands.size()==1 &&
          (!e.routineResolved || (e.extraOrEmpty().routineSchema=="pg_catalog" && e.routineKind==RoutineKind::TableFunction))) {
        const auto &array=operands.front();
        if (array.arrayDimensions>0 && array.opaqueName.empty()) {
          type=array;
          type.arrayDimensions=0;
          type.nullability=Nullability::Nullable;
        }
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && op && op->name=="GENERATE_SERIES" &&
          operands.size()>=2 && operands.size()<=4 &&
          (!e.routineResolved || (e.extraOrEmpty().routineSchema=="pg_catalog" && e.routineKind==RoutineKind::TableFunction))) {
        const auto exactNumeric=[](const auto &operand) {
          return !operand.arrayDimensions && operand.opaqueName.empty() &&
              (operand.family==TypeFamily::Integer || operand.family==TypeFamily::Decimal ||
               operand.family==TypeFamily::Unknown || operand.family==TypeFamily::Null);
        };
        if (operands.size()<=3 && std::all_of(operands.begin(),operands.end(),exactNumeric)) {
          const auto has=[&](TypeFamily family,int bits=0) {
            return std::any_of(operands.begin(),operands.end(),[&](const auto &operand) {
              return operand.family==family && (!bits || operand.bits==bits);
            });
          };
          if (has(TypeFamily::Decimal)) type.family=TypeFamily::Decimal;
          else if (has(TypeFamily::Integer,64)) type=pgNumericLiteral("2147483648");
          else if (has(TypeFamily::Integer,32)) type=pgNumericLiteral("0");
        } else if (operands.size()>=3 && operands[0].family==TypeFamily::Timestamp &&
                   operands[1].family==TypeFamily::Timestamp && operands[2].family==TypeFamily::Interval &&
                   std::none_of(operands.begin(),operands.end(),[](const auto &operand) { return operand.arrayDimensions; })) {
          type=operands[0].timeZone==TimeZoneKind::With?operands[0]:operands[1];
          type.precision.reset();
        }
        type.nullability=Nullability::NotNull;
        break;
      }
      if (e.routineResolved) {
        if (e.extraOrEmpty().routineType) type = *e.extraOrEmpty().routineType;
        // The catalog binds a family of native overloads by name and arity.
        // Infer its exact aggregate result from the bound argument instead of
        // treating the intersection of all overloads as an exact result.
        const bool nativeAggregate = (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && e.extraOrEmpty().routineSchema == "pg_catalog") ||
                                     (dialectSpecFor(c.dialect).isFamily(DialectFamily::Db2) && e.extraOrEmpty().routineSchema == "SYSIBM");
        if (!nativeAggregate || e.routineKind != RoutineKind::Aggregate || !op || op->kind != RoutineKind::Aggregate)
          break;
      }
      if (!op) break;
      if (!e.routineResolved && !e.oracleOrEmpty().collectionSubscript) {
        if (e.sqlServerOrEmpty().jsonClause && e.sqlServerOrEmpty().jsonClause->kind == SqlServerJsonClause::Kind::Returning) {
          if (e.castType) {
            const auto resolved = resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Cast);
            type = resolved.error.empty() ? resolved.type : SqlType{};
          } else if (!e.name.empty()) {
            type = categoryType(typeCategory(e.name, c.dialect));
          }
        } else {
          auto commonValue = [](ValueType a, ValueType b) {
            if (a == ValueType::Null) return b;
            if (b == ValueType::Null) return a;
            if (a == b) return a;
            if ((a == ValueType::Integer && b == ValueType::Decimal) ||
                (b == ValueType::Integer && a == ValueType::Decimal))
              return ValueType::Decimal;
            return ValueType::Unknown;
          };
          switch (op->resultRule()) {
          case OperatorResultRule::Fixed:
            type = categoryType(op->fixedResult);
            break;
          case OperatorResultRule::FromFirst:
            type = categoryType(valueCategory(child(0)));
            break;
          case OperatorResultRule::Common:
          case OperatorResultRule::CommonFromSecond: {
            auto acc = ValueType::Null;
            const std::size_t first = op->resultRule() == OperatorResultRule::CommonFromSecond ? 1 : 0;
            for (std::size_t i = first; i < e.argumentCount(); ++i)
              acc = commonValue(acc, valueCategory(child(i)));
            type = categoryType(acc);
            break;
          }
          case OperatorResultRule::Unknown:
            break;
          }
        }
      }
      const auto name=asciiUpper(e.name.back());
      const bool pg=dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres),ora=dialectTypeTraits(c.dialect).supportsOracleNumber,
        my=syntaxDialectTraits(c.dialect).isMySql;
      if (ora && e.value == "KEYWORD" && (name == "SESSIONTIMEZONE" || name == "DBTIMEZONE")) {
        type = categoryType(ValueType::String);
        type.nullability = Nullability::NotNull;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Db2) && op->kind == RoutineKind::Window) {
        if (name == "PERCENT_RANK" || name == "CUME_DIST" || name == "RATIO_TO_REPORT") {
          type = {};
          type.opaqueName = {"DECFLOAT"};
          type.opaqueArguments = {std::to_string(int(TokenKind::Number)) + ":34"};
          type.nullability = name == "RATIO_TO_REPORT" ? Nullability::Nullable : Nullability::NotNull;
        } else if (name == "NTILE") {
          const auto input = child(0);
          type = categoryType(ValueType::Integer);
          type.bits = input.family == TypeFamily::Integer ? input.bits : std::optional<int>{64};
          type.unsignedInteger = false;
          type.nullability = input.nullability;
        } else if (op->resultFromFirst) {
          type = child(0);
          type.nullability = Nullability::Nullable;
        } else {
          // Db2 numbering and both spellings of the ranking operators return BIGINT.
          type = categoryType(ValueType::Integer, Nullability::NotNull);
          type.bits = 64;
          type.unsignedInteger = false;
        }
        break;
      }
      if (pg && op->kind==RoutineKind::Window &&
          ((name=="NTILE" && !operands.empty()) ||
           ((name=="NTH_VALUE" || name=="LAG" || name=="LEAD") && operands.size()>1))) {
        const auto position=name=="NTILE"?0u:1u;
        const auto &argument=operands.at(position);
        if (argument.opaqueName.empty() && (argument.arrayDimensions || (knownPgCategory(argument) &&
            (argument.family!=TypeFamily::Integer || (argument.bits && *argument.bits>32)))))
          c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[position]).origin,
                   name+" requires a PostgreSQL integer argument in this position");
      }
      if (op->kind==RoutineKind::Window &&
          dialectTypeTraits(c.dialect).supportsMySqlWindowArgChecks &&
          ((name=="NTILE" && !operands.empty()) ||
           ((name=="NTH_VALUE" || name=="LAG" || name=="LEAD") && operands.size()>1))) {
        const auto wt=dialectTypeTraits(c.dialect); const bool tidb=wt.hasTiDbTypeRules;
        const auto position=name=="NTILE"?0u:1u;
        const auto &argument=q.expressions.at(e.operands.at(position));
        const bool positive=name=="NTILE" || (name=="NTH_VALUE" && wt.requiresPositiveNthValue);
        const bool exactInteger=tidb || (wt.supportsMySqlNativeJson && name=="NTH_VALUE");
        const bool nullForbidden=(wt.forbidsNullNthValue && name=="NTH_VALUE") ||
            (wt.forbidsNullNtile && name=="NTILE");
        auto report=[&](const std::string &message) { c.report(DiagnosticCode::InvalidQueryShape,argument.origin,message); };
        if (argument.kind==ExprKind::Null && nullForbidden)
          report(name+" does not permit a NULL position/bucket count in this dialect");
        if (positive && argument.kind==ExprKind::Boolean && argument.value=="FALSE")
          report(name+" requires a positive position/bucket count");
        if (exactInteger && argument.kind==ExprKind::String)
          report(name+" requires an integer-typed argument, not a string literal");
        if (((dialectTypeTraits(c.dialect).supportsMySqlNativeJson && name=="NTH_VALUE") ||
             (tidb && (name=="NTILE" || name=="NTH_VALUE"))) &&
            argument.kind==ExprKind::Name && argument.binding)
          report(name+" requires an execution-constant argument rather than a query column");
        const ModelExpression *literal=&argument;
        bool negative=false;
        if (argument.kind==ExprKind::Unary && argument.operands.size()==1 &&
            (argument.value=="-" || argument.value=="+")) {
          negative=argument.value=="-";
          literal=&q.expressions.at(argument.operands.front());
        }
        const auto &sqlType=operands.at(position);
        if (exactInteger && literal->kind!=ExprKind::Number && argument.kind!=ExprKind::String &&
            argument.kind!=ExprKind::Null && sqlType.opaqueName.empty() &&
            (sqlType.family==TypeFamily::Decimal || sqlType.family==TypeFamily::Floating ||
             sqlType.family==TypeFamily::String || sqlType.family==TypeFamily::Character ||
             sqlType.family==TypeFamily::VarCharacter || sqlType.family==TypeFamily::Date ||
             sqlType.family==TypeFamily::Time || sqlType.family==TypeFamily::Timestamp ||
             sqlType.family==TypeFamily::Interval || sqlType.family==TypeFamily::Bytes ||
             sqlType.family==TypeFamily::Binary || sqlType.family==TypeFamily::VarBinary))
          report(name+" requires an integer-typed execution-constant argument");
        if (literal->kind==ExprKind::Number) {
          std::uint64_t value=0;
          const auto end=literal->value.data()+literal->value.size();
          const auto parsed=std::from_chars(literal->value.data(),end,value);
          const bool integer=!literal->value.empty() && parsed.ec==std::errc{} && parsed.ptr==end;
          if (exactInteger && !integer)
            report(name+" requires an integer-typed numeric literal");
          if (positive && integer && (value==0 || negative))
            report(name+" requires a positive position/bucket count");
          if (integer && !negative && value>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) &&
              (wt.supportsMySqlNativeJson || (wt.hasMariaDbTypeSystem && name=="NTILE")))
            report(name+" integer literal exceeds this dialect's signed execution range");
        }
      }
      const bool h2 = dialectTypeTraits(c.dialect).usesUtf16CharLength;
      if (q.ext().h2ActiveMode == SqlExtension::H2Oracle && name == "HEXTORAW" && operands.size() == 1) {
        type.family = TypeFamily::VarBinary;
        type.lengthUnit = LengthUnit::Bytes;
        type.nullability = child(0).nullability;
        const auto &argument = q.expressions.at(e.operands.front());
        if (argument.kind == ExprKind::String) {
          const auto size = argument.value.size();
          if (size % 2 || argument.value.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            c.report(DiagnosticCode::InvalidQueryShape, argument.origin, "H2 HEXTORAW requires pairs of hexadecimal digits");
          else type.length = size / 2;
        }
        break;
      }
      const bool openGaussMySql = c.options.extension == SqlExtension::OpenGauss &&
          c.options.openGaussMode && isMySqlOpenGaussMode(*c.options.openGaussMode);
      const bool dmClock = c.options.extension == SqlExtension::Dameng;
      if(pg || ora || my || h2 || dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer)) {
        if(name=="NOW" || name=="CURRENT_TIMESTAMP" || name=="LOCALTIMESTAMP" || name=="GETDATE" || name=="SYSDATETIME" || name=="SYSDATE" || name=="SYSTIMESTAMP" || (my && name=="UTC_TIMESTAMP") ||
           (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && (name=="GETUTCDATE" || name=="SYSUTCDATETIME" || name=="SYSDATETIMEOFFSET"))) {
          type={};type.family=TypeFamily::Timestamp;
          type.timeZone=(pg && (name=="NOW" || name=="CURRENT_TIMESTAMP")) || (ora && (name=="SYSTIMESTAMP" || name=="CURRENT_TIMESTAMP"))?TimeZoneKind::With:TimeZoneKind::Without;
          if (dialectTypeTraits(c.dialect).usesZeroDefaultTimestampPrecision && (name == "CURRENT_TIMESTAMP" || name == "SYSTIMESTAMP"))
            type.timeZone = TimeZoneKind::With;
          if (q.ext().h2ActiveMode == SqlExtension::H2Oracle) {
            if (name == "SYSDATE") type.precision = 0;
            if (name == "SYSTIMESTAMP") {
              if (e.operands.empty()) type.precision = 6;
              else {
                const auto &value = q.expressions.at(e.operands.front()).value;
                if (value.size() == 1 && value.front() >= '0' && value.front() <= '9')
                  type.precision = value.front() - '0';
              }
            }
          }
          if (c.options.extension == SqlExtension::OpenGauss && (name == "CURRENT_TIMESTAMP" || name == "NOW")) {
            if (openGaussMySql) type.timeZone = TimeZoneKind::Without;
            else if (!c.options.openGaussMode) type.timeZone = TimeZoneKind::Unknown;
          }
          if(my || name=="GETDATE")type.flavor="datetime";
          if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer)) {
            if (name == "CURRENT_TIMESTAMP" || name == "GETUTCDATE") type.flavor = "datetime";
            if (name == "SYSDATETIMEOFFSET") type.timeZone = TimeZoneKind::With;
          }
          if(ora && name=="SYSDATE")type.flavor="oracle-date";
          type.nullability=Nullability::NotNull;
        } else if(name=="CURRENT_DATE" || (h2 && name=="TODAY") || (my && (name=="CURDATE" || name=="UTC_DATE"))) {
          type = {};
          type.family = ora && !dmClock ? TypeFamily::Timestamp : TypeFamily::Date;
          if (ora && !dmClock) type.flavor = "oracle-date";
          type.nullability=Nullability::NotNull;
        } else if(name=="CURRENT_TIME" || name=="LOCALTIME" || (dmClock && name=="CURTIME") ||
                  (my && (name=="CURTIME" || name=="UTC_TIME"))) {
          type={};type.family=TypeFamily::Time;
          const bool zoned = ((pg || h2) && name == "CURRENT_TIME" && !openGaussMySql) ||
              (dmClock && (name == "CURRENT_TIME" || name == "CURTIME"));
          type.timeZone = zoned ? TimeZoneKind::With : TimeZoneKind::Without;
          if (c.options.extension == SqlExtension::OpenGauss && !c.options.openGaussMode && name == "CURRENT_TIME")
            type.timeZone = TimeZoneKind::Unknown;
          type.nullability=Nullability::NotNull;
        }
      }
      if((my || dialectSpecFor(c.dialect).isFamily(DialectFamily::Db2)) && (name=="DATE" || name=="TIME" || name=="TIMESTAMP")) {
        type={};type.family=name=="DATE"?TypeFamily::Date:name=="TIME"?TypeFamily::Time:TypeFamily::Timestamp;
        if(my && name=="TIMESTAMP")type.flavor="datetime";
        type.nullability=Nullability::Nullable;
      }
      if(my && (name=="DATE_ADD" || name=="DATE_SUB" || name=="ADDDATE" || name=="SUBDATE") && child(1).family==TypeFamily::Interval) {
        type=child(0);const auto u=child(1).intervalUnit;
        const bool dateUnit=u==IntervalUnit::Year || u==IntervalUnit::Quarter || u==IntervalUnit::Month || u==IntervalUnit::Week || u==IntervalUnit::Day || u==IntervalUnit::YearMonth;
        if(type.family==TypeFamily::Date && !dateUnit)type.family=TypeFamily::Timestamp;
        if(type.family==TypeFamily::Timestamp)type.flavor="datetime";
        if(type.family==TypeFamily::Time && dateUnit)type={};
        type.nullability=Nullability::Nullable;
      }
      if(type.family==TypeFamily::Timestamp || type.family==TypeFamily::Time) {
        const bool precisionFunction=name=="NOW" || name=="CURRENT_TIMESTAMP" || name=="CURRENT_TIME" || name=="LOCALTIME" || name=="LOCALTIMESTAMP" ||
          (dmClock && (name=="CURTIME" || name=="GETDATE")) ||
          (my && (name=="CURTIME" || name=="UTC_TIME" || name=="UTC_TIMESTAMP"));
        if(precisionFunction && !e.operands.empty()) {
          const auto &argument=q.expressions.at(e.operands[0]);
          const bool dynamicNow=dialectTypeTraits(c.dialect).supportsDynamicNow && name=="NOW";
          const auto *literal=&argument;
          bool negative=false;
          if (dynamicNow && argument.kind==ExprKind::Unary && argument.operands.size()==1 &&
              (argument.value=="+" || argument.value=="-")) {
            negative=argument.value=="-";
            literal=&q.expressions.at(argument.operands.front());
          }
          if (dynamicNow && literal->kind==ExprKind::Null) type.precision=0;
          else if (literal->kind==ExprKind::Number && !literal->value.empty() &&
                   literal->value.find_first_not_of("0123456789")==std::string::npos) {
            auto digits=std::string_view(literal->value);
            const auto nonzero=digits.find_first_not_of('0');
            if (nonzero==std::string_view::npos) type.precision=0;
            else {
              digits.remove_prefix(nonzero);
              const int maximum = (ora || h2) && !(dmClock && type.family == TypeFamily::Time) ? 9 : 6;
              if (negative || digits.size()>1 || digits.front()>'0'+maximum)
                c.report(DiagnosticCode::InvalidQueryShape,argument.origin,"temporal precision is outside this dialect's supported range");
              else type.precision=digits.front()-'0';
            }
          } else if (dynamicNow) {
            // TiDB NOW accepts expressions and performs an integer cast at
            // evaluation time. Do not invent a literal-only grammar or fsp.
            type.precision.reset();
          } else c.report(DiagnosticCode::InvalidQueryShape,argument.origin,"temporal precision requires an integer literal");
        } else if (dmClock && precisionFunction) type.precision = 6;
        else if(my && precisionFunction)type.precision=0;
        else if(h2 && precisionFunction)type.precision=type.family==TypeFamily::Time?0:6;
      }
      if(op->kind==RoutineKind::Aggregate) {
        auto input = child(0);
        const bool predicate = syntaxDialectTraits(c.model.sourceProfile(q)).isNativeMySql &&
            (name == "SUM" || name == "AVG") && !e.operands.empty() &&
            mysqlPredicateNumber(q.expressions.at(e.operands.front()), input);
        if (predicate) input = mysqlPredicateInteger(input.nullability);
        const auto resolved = dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird) &&
            (name == "SUM" || name == "AVG" || name == "MIN" || name == "MAX")
            ? firebirdAggregateType(name, input,
                featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
            : resolveAggregateType(c.dialect, name, input, c.options.db2Aggregates);
        if(!resolved.error.empty())c.report(DiagnosticCode::InvalidQueryShape,e.operands.empty()?e.origin:q.expressions.at(e.operands[0]).origin,resolved.error);
        if(resolved.type.family!=TypeFamily::Unknown || !resolved.type.opaqueName.empty())type=resolved.type;
        if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && type.family == TypeFamily::Decimal &&
            (name == "SUM" || name == "AVG") && !e.operands.empty()) {
          type.unsignedInteger = false;
          if (predicate) e.type = valueCategory(type);
          const auto shape = mysqlExactShape(q, e.operands.front(), operands.front());
          const auto growth = name == "SUM" ? std::optional<int>(22) : mysqlDivisionIncrement(c.options);
          if (shape && growth) {
            type.precision = std::min(mysqlMaxPrecision, shape->first + *growth);
            type.scale = name == "SUM" ? shape->second : std::min(mysqlMaxScale, shape->second + *growth);
          }
        }
      }
      if(name=="COUNT" || name=="COUNT_BIG" || name=="ROW_NUMBER" || name=="RANK" || name=="DENSE_RANK" || name=="GROUPING") {
        type.nullability=Nullability::NotNull;
        if(dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && (name=="COUNT" || name=="COUNT_BIG"))type.nullability=Nullability::Unknown;
      } else if (extremumName(name) && c.options.extension == SqlExtension::None &&
                 (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) || dialectTypeTraits(c.dialect).supportsMySqlNativeJson) && !operands.empty()) {
        if (extremumNulls(c.model.sourceProfile(q)) == ExtremumNulls::Ignore) {
          for (std::size_t i = 0; i < operands.size(); ++i) {
            if (sqlServerMethodOwner(operands[i].opaqueName) == SqlServerMethodOwner::Xml) {
              c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.at(i)).origin,
                       "SQL Server GREATEST and LEAST do not support XML");
              break;
            }
          }
          type = tsqlBranchType(q, e, operands);
          if (type.family == TypeFamily::Null) type = sqlServerNumericLiteral("0");
          type.nullability = combined(operands);
          for (const auto &arg : operands)
            if (arg.nullability == Nullability::NotNull) { type.nullability = Nullability::NotNull; break; }
        } else {
          type = mysqlBranchType(q, e, operands);
          type.nullability = combined(operands);
        }
        e.type = valueCategory(type);
      } else if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && c.options.extension == SqlExtension::None &&
                 name == "CHOOSE" && operands.size() >= 3) {
        // The selector does not contribute to the result type. A dynamic
        // selector can miss every branch, even if all candidates are NOT NULL.
        type = tsqlBranchType(q, e, {operands.begin() + 1, operands.end()});
        const auto position = sqlServerChoicePosition(q, e);
        type.nullability = position && *position ? operands[*position].nullability : Nullability::Nullable;
        e.type = valueCategory(type);
      } else if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && name == "ISNULL" && operands.size() == 2) {
        // Only an untyped NULL literal takes the fallback's type. In
        // particular CAST(NULL AS varchar(n)) still limits the replacement.
        const bool untyped = q.expressions.at(e.operands.front()).kind == ExprKind::Null;
        type = operands[untyped ? 1 : 0];
        if (untyped && q.expressions.at(e.operands.back()).kind == ExprKind::Null) {
          type = sqlServerNumericLiteral("0");
          type.nullability = Nullability::Nullable;
        } else if (operands[0].nullability == Nullability::NotNull ||
                   operands[1].nullability == Nullability::NotNull) {
          type.nullability = Nullability::NotNull;
        }
        e.type = valueCategory(type);
      } else if (ora && (c.options.extension == SqlExtension::None || c.options.extension == SqlExtension::Dameng) &&
                 extremumName(c.model.sourceProfile(q), name) && !operands.empty()) {
        type = oracleExtremum(q, e, operands);
        e.type = valueCategory(type);
      } else if (oracleNullFunctionName(c.model.sourceProfile(q), name) && operands.size() >= 2) {
        type = oracleNullFunction(q, e, operands, name == "NULLIF");
        e.type = valueCategory(type);
      } else if (ora && oracleLnnvl(c.model.sourceProfile(q), e)) {
        type = categoryType(ValueType::Boolean, Nullability::NotNull);
        e.type = ValueType::Boolean;
      } else if (ora && (c.options.extension == SqlExtension::None || c.options.extension == SqlExtension::Dameng) &&
                 name == "DECODE" && operands.size() >= 3) {
        type = oracleDecode(q, e, operands);
        e.type = valueCategory(type);
      } else if (ora && (c.options.extension == SqlExtension::None || c.options.extension == SqlExtension::Dameng) &&
                 ((name == "NVL2" && operands.size() == 3) || (operands.size() == 2 &&
                   (name == "NVL" || (c.options.extension == SqlExtension::Dameng && (name == "IFNULL" || name == "ISNULL")))))) {
        const bool choose = name == "NVL2";
        const auto &left = operands[choose ? 1 : 0];
        const auto &right = operands.back();
        type = commonResult({left, right}, e.origin);
        const auto a = valueCategory(left), b = valueCategory(right);
        if (c.options.extension == SqlExtension::None) {
          // Oracle converts to the character operand's character set. The
          // length of the converted result is not the first literal's length.
          if (a == ValueType::String && (b == ValueType::String || b == ValueType::Integer ||
              b == ValueType::Decimal || b == ValueType::Null)) {
            type = categoryType(ValueType::String, combined({left, right}));
            type.family = TypeFamily::VarCharacter;
            type.characterSet = left.characterSet;
            type.nationalCharacter = left.nationalCharacter;
          } else if ((a == ValueType::Integer && b == ValueType::Decimal) ||
                     (a == ValueType::Decimal && b == ValueType::Integer)) {
            type = categoryType(ValueType::Decimal, combined({left, right}));
          }
        }
        if (choose) {
          if (operands.front().family == TypeFamily::Null) type.nullability = right.nullability;
          else if (operands.front().nullability == Nullability::NotNull) type.nullability = left.nullability;
        } else if (left.nullability == Nullability::NotNull || right.nullability == Nullability::NotNull) {
          type.nullability = Nullability::NotNull;
        }
        e.type = valueCategory(type);
      } else if (my && name == "IF" && operands.size() == 3) {
        type = mysqlBranchType(q, e, {operands[1], operands[2]});
        if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson) e.type = valueCategory(type);
      } else if (name == "COALESCE" || (my && name == "IFNULL") ||
                 ((dialectTypeTraits(c.dialect).supportsNvlAndNvl2 || q.context.edbCompatibility) && name == "NVL")) {
        if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer)) {
          type = tsqlBranchType(q, e, operands);
          e.type = valueCategory(type);
        } else {
          if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson) {
            type = mysqlBranchType(q, e, operands);
            e.type = valueCategory(type);
          } else type = commonResult(operands, e.origin);
          for (const auto &operand : operands)
            if (operand.nullability == Nullability::NotNull) { type.nullability = Nullability::NotNull; break; }
        }
      } else if ((dialectTypeTraits(c.dialect).supportsNvlAndNvl2 || q.context.edbCompatibility) && name == "NVL2" && operands.size() == 3) {
        type = commonResult({operands[1], operands[2]}, e.origin);
      } else if (c.options.extension == SqlExtension::MariaDbOracle && name == "CONCAT") {
        type = mariaDbOracleConcatType(operands);
      } else if ((c.options.extension == SqlExtension::MariaDbOracle || q.context.edbCompatibility) &&
                 name == "DECODE" && operands.size() >= 3) {
        std::vector<SqlType> results;
        for (std::size_t i = 2; i < operands.size(); i += 2) results.push_back(operands[i]);
        if (operands.size() % 2 == 0) results.push_back(operands.back());
        else results.push_back(categoryType(ValueType::Null, Nullability::Nullable));
        type = commonResult(results, e.origin);
        if (q.context.edbCompatibility) e.type = valueCategory(type);
      } else if ((pg || (q.ext().h2ActiveMode && supportsH2ModeFeature(*q.ext().h2ActiveMode, H2ModeFeature::IgnoreNullExtremes))) &&
                 extremumName(name)) {
        if (pg && c.options.extension == SqlExtension::None) checkPostgresExtremum(q, e, operands);
        type = commonResult(operands, e.origin);
        if (pg && c.options.extension == SqlExtension::None) e.type = valueCategory(type);
        if (q.context.edbCompatibility && q.context.edbCompatibility->greatestLeastPropagateNull) {
          type.nullability = combined(operands);
        } else {
          for (const auto &operand : operands)
            if (operand.nullability == Nullability::NotNull) {
              type.nullability = Nullability::NotNull;
              break;
            }
        }
      } else if (pg && c.options.extension == SqlExtension::None && name == "NULLIF") {
        type = postgresNullIf(q, e, operands);
        e.type = valueCategory(type);
      } else if (name=="NULLIF") {
        const auto left = child(0), right = child(1);
        type = left;
        // PostgreSQL has equality overloads for different widths within
        // the integer and floating families. Those preserve the left type.
        if (pg && (pgUntyped(left) ||
                   (pgNumericRank(left) && pgNumericRank(right) && left.family != right.family)))
          type = commonResult(operands, e.origin);
        type.nullability = Nullability::Nullable;
      }
      else if(dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && name.compare(0,6,"ERROR_")==0) {
        type.nullability=Nullability::Nullable; if(type.family==TypeFamily::Integer) { type.bits=32; type.unsignedInteger=false; }
      } else if ((pg || dialectTypeTraits(c.dialect).hasTiDbTypeRules) && name=="NTILE") {
        if (pg) type=pgNumericLiteral("0"); type.nullability=Nullability::Nullable;
      } else if(name=="FIRST_VALUE" || name=="LAST_VALUE" || name=="NTH_VALUE") {
        const auto input = child(0);
        if (!input.arrayDimensions && !input.sqliteAffinity && input.opaqueName.empty() && (input.family == TypeFamily::Integer || input.family == TypeFamily::Boolean)) type=input;
        type.nullability=Nullability::Nullable;
      } else if(op->kind==RoutineKind::Aggregate && !(dialectTypeTraits(c.dialect).sqliteAffinityTyping && name=="TOTAL")) type.nullability=Nullability::Nullable;
      if (type.family == TypeFamily::Unknown && op->kind != RoutineKind::Aggregate && !ora && name != "GREATEST" && name != "LEAST" && name != "COALESCE" && name != "NULLIF" && name != "NVL" && name != "NVL2" && name != "IFNULL" && name != "IF" && name != "DECODE" &&
          std::all_of(operands.begin(), operands.end(), [](const SqlType &a) { return a.opaqueName.empty() && a.family != TypeFamily::Unknown; }))
        if (const auto reg = inferCallTypeFromRegistry(name, dialectSpecFor(c.dialect).family, operands)) { type = *reg; e.type = valueCategory(type); }
      break;
  } while (false);
}
} // namespace type_inference_detail
} // namespace quesail::sql::compiler
