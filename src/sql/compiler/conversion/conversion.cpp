#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "conversion_dialect_rules.hpp"
#include "procedural_portable_converter.hpp"
namespace quesail::sql::compiler { using namespace conversion_detail;
namespace conversion_ddl_detail {
struct LowerStatementContext {
  ModelProgram &model;
  ModelStatement &q;
  Dialect source;
  Dialect target;
  const ConversionOptions &options;
  std::vector<Diagnostic> &errors;
  const ConversionChanges &change;
  const LanguageOptions &targetLanguage;
  std::vector<FidelityEntry> &activeFidelity;
  std::vector<std::optional<bool>> &exactSetArms;
  bool family;
  bool explicitGrouping;
  bool portableMode;
  bool useCanonicalMatrix;
  const std::function<void(std::vector<std::string> &, SourceRange)> &mappedName;
  const std::function<void(BasicTypeSpec<std::vector<std::string>> &)> &mappedType;
};
bool rewriteStatementPreChecks(LowerStatementContext &ctx);
void rewriteStatementDdl(LowerStatementContext &ctx);
} // namespace conversion_ddl_detail
namespace {
void mapName(std::vector<std::string> &name, const ConversionOptions &options) {
  if (name.size() < 2)
    return;
  for (const auto &mapping : options.qualifiers)
    if (name.size() > mapping.source.size() &&
        std::equal(mapping.source.begin(), mapping.source.end(),
                   name.begin())) {
      std::vector<std::string> mapped = mapping.target;
      mapped.insert(mapped.end(), name.begin() + mapping.source.size(),
                    name.end());
      name = std::move(mapped);
      return;
    }
}
void mapType(BasicTypeSpec<std::vector<std::string>> &type, Dialect source,
             Dialect target, std::vector<Diagnostic> &errors) {
  mapTypeViaSpec(type, source, target, errors);
}
} // namespace
namespace {
void convertCast(ModelProgram &program,ModelStatement &q,ModelExpression &e,Dialect source,Dialect target,
                 std::vector<Diagnostic> &errors) {
  convertCastViaSpec(program, q, e, source, target, errors);
}
} // namespace
namespace conversion_detail {
const char *postgresScalarArrayElement(const SqlType &type) {
  if (type.arrayDimensions != 1 || type.structured || !type.opaqueName.empty() || type.sqliteAffinity)
    return nullptr;
  if (type.family == TypeFamily::Boolean) return "BOOLEAN";
  if (type.family == TypeFamily::VarBinary && type.flavor.empty()) return "BYTEA";
  if (type.family != TypeFamily::Integer || type.unsignedInteger != false) return nullptr;
  if (type.bits == 16) return "SMALLINT";
  if (type.bits == 32) return "INTEGER";
  if (type.bits == 64) return "BIGINT";
  return nullptr;
}
} // namespace conversion_detail
namespace {
bool expandTrinoUnnestRowArray(const ModelStatement &query, const ModelExpression &array,
                              const StructuredSqlType &row, ModelTrinoUnnest &lowered,
                              TrinoUnnestExpressions &expressions, std::vector<Diagnostic> &errors) {
  if (array.kind != ExprKind::ArrayConstructor || array.query || array.operands.empty() ||
      std::any_of(array.operands.begin(), array.operands.end(), [&](auto id) {
        const auto &value = query.expressions.at(id);
        return value.kind != ExprKind::Null &&
               (value.kind != ExprKind::Row || value.operands.size() != row.fields.size());
      })) {
    issue(errors, array.origin, "UNNEST conversion needs a constructed array of explicit ROW or NULL values");
    return false;
  }
  if (query.expressions.size() + expressions.appended.size() + row.fields.size() > expressions.nodeLimit) {
    errors.push_back({DiagnosticCode::ResourceLimit, array.origin, "ROW array conversion exceeds the target expression limit"});
    return false;
  }
  for (std::size_t column = 0; column < row.fields.size(); ++column) {
    auto arrayType = row.fields[column];
    ++arrayType.arrayDimensions;
    const auto *element = postgresScalarArrayElement(arrayType);
    if (!element) {
      issue(errors, array.origin, "ROW array conversion requires Boolean, signed 16/32/64-bit integer or VARBINARY fields");
      return false;
    }
    ModelExpression fieldArray;
    fieldArray.kind = ExprKind::ArrayConstructor;
    fieldArray.origin = array.origin;
    fieldArray.value = "ARRAY";
    fieldArray.operands.reserve(array.operands.size());
    for (const auto id : array.operands) {
      const auto &rowValue = query.expressions.at(id);
      const auto field = rowValue.kind == ExprKind::Null ? id : rowValue.operands[column];
      const auto &value = query.expressions.at(field);
      const auto family = arrayType.family;
      if (value.kind != ExprKind::Null &&
          !((family == TypeFamily::Boolean && value.kind == ExprKind::Boolean) ||
            (family == TypeFamily::VarBinary && value.kind == ExprKind::BinaryLiteral) ||
            (family == TypeFamily::Integer && exactSignedIntegerLiteral(query, field, false)))) {
        issue(errors, value.origin, "ROW array conversion requires exact literal fields");
        return false;
      }
      if (value.kind == ExprKind::BinaryLiteral)
        expressions.binaryLiterals.insert(field);
      fieldArray.operands.push_back(field);
    }
    lowered.syntax.arguments.push_back(static_cast<ExprId>(query.expressions.size() + expressions.appended.size()));
    lowered.postgresElementTypes.emplace_back(element);
    expressions.appended.push_back(std::move(fieldArray));
  }
  return true;
}
enum class TrinoUnnestLowering { Declined, ScalarArrays, RowArrays };
TrinoUnnestLowering lowerTrinoUnnestToPostgres(const ModelProgram &program, const ModelStatement &query,
                                             ModelTable &table, TrinoUnnestExpressions &expressions,
                                             std::vector<Diagnostic> &errors) {
  const auto &syntax = table.trinoUnnest->syntax;
  if (table.alias.empty() || table.columnAliases.empty()) {
    issue(errors, syntax.origin, "UNNEST needs explicit names for every target column, including ordinality");
    return TrinoUnnestLowering::Declined;
  }
  auto lowered = std::make_shared<ModelTrinoUnnest>(*table.trinoUnnest);
  lowered->syntax.arguments.clear();
  lowered->postgresElementTypes.clear();
  auto result = TrinoUnnestLowering::ScalarArrays;
  for (const auto id : syntax.arguments) {
    const auto &argument = query.expressions.at(id);
    const auto &type = program.types.get(argument.sqlType);
    if (type.arrayDimensions == 1 && type.structured && type.structured->kind == StructuredTypeKind::Row) {
      if (!expandTrinoUnnestRowArray(query, argument, *type.structured, *lowered, expressions, errors))
        return TrinoUnnestLowering::Declined;
      result = TrinoUnnestLowering::RowArrays;
      continue;
    }
    const auto *element = postgresScalarArrayElement(type);
    if (!element) {
      issue(errors, argument.origin,
            "UNNEST conversion requires one-dimensional Boolean, signed 16/32/64-bit integer or VARBINARY arrays");
      return TrinoUnnestLowering::Declined;
    }
    const bool binary = std::string_view(element) == "BYTEA";
    const auto arrayConstructor = [&](const ModelExpression &array) {
      if (array.kind != ExprKind::ArrayConstructor || array.query) return false;
      if (!binary) return true;
      if (!std::all_of(array.operands.begin(), array.operands.end(), [&](auto child) {
            const auto kind = query.expressions.at(child).kind;
            return kind == ExprKind::BinaryLiteral || kind == ExprKind::Null;
          }))
        return false;
      for (const auto child : array.operands)
        if (query.expressions.at(child).kind == ExprKind::BinaryLiteral)
          expressions.binaryLiterals.insert(child);
      return true;
    };
    lowered->syntax.arguments.push_back(id);
    lowered->postgresElementTypes.emplace_back(element);
    if (arrayConstructor(argument)) continue;
    if (argument.kind == ExprKind::Cast && argument.value.empty() && argument.castType &&
        (!binary || (argument.castType->name.size() == 1 && asciiUpper(argument.castType->name.front()) == "VARBINARY" &&
                     (argument.castType->nameQuoted.empty() || !argument.castType->nameQuoted.front()))) &&
        argument.operands.size() == 1) {
      const auto &operand = query.expressions.at(argument.operands.front());
      if (operand.kind == ExprKind::Null ||
          ((binary || operand.operands.empty()) && arrayConstructor(operand))) {
        expressions.arrayCasts.insert(id);
        continue;
      }
    }
    // PostgreSQL array columns can store several dimensions even with a
    // declaration of INTEGER[]. Require an expression that constructs a vector.
    issue(errors, argument.origin, binary ?
        "VARBINARY UNNEST conversion needs byte literals, NULL elements or a typed empty/NULL array" :
        "UNNEST conversion needs a constructed array or typed NULL with proven dimensions");
    return TrinoUnnestLowering::Declined;
  }
  if (table.columnAliases.size() != lowered->syntax.arguments.size() + std::size_t(syntax.withOrdinality)) {
    issue(errors, syntax.origin, "UNNEST needs explicit names for every target column, including ordinality");
    return TrinoUnnestLowering::Declined;
  }
  table.trinoUnnest = std::move(lowered);
  return result;
}
} // namespace

bool lowerTarget(ModelProgram &model, Dialect target,
                 const ConversionOptions &options,
                 std::vector<Diagnostic> &errors, const ConversionChanges &change,
                 std::vector<FidelityEntry> *fidelityEntries) {
  using Change = ConversionChangeKind;
  std::vector<FidelityEntry> localFidelityEntries;
  auto &activeFidelity = fidelityEntries ? *fidelityEntries : localFidelityEntries;
  const auto source = model.sourceDialect;
  const bool portableMode = options.mode == ConversionMode::Portable;
  const bool useCanonicalMatrix = (options.enableCanonicalFunctionMatrix || portableMode) && source != target;
  const bool family = sameFamily(source, target);
  const bool oracleSource = dialectSpecFor(source).isFamily(DialectFamily::Oracle);
  const auto targetLanguage = conversionTargetLanguage(options);
  const auto targetCaps = targetDialectCapabilities({target, targetLanguage.extension});
  const bool firebirdPrecisionEpochChange = dialectSpecFor(source).isFamily(DialectFamily::Firebird) && target == source &&
      featureStatus(source, options.language, SqlFeature::FirebirdExtendedTypes) !=
          featureStatus(target, targetLanguage, SqlFeature::FirebirdExtendedTypes);
  const bool explicitGrouping =
      featureStatus(target, targetLanguage, SqlFeature::PostgresGroupingQuantifier) == FeatureStatus::Available;
  const bool nativeOracleGroupingAll =
      featureStatus(target, targetLanguage, SqlFeature::OracleGroupingAll) == FeatureStatus::Available;
  const bool inlineOracleAliases =
      featureStatus(source, options.language, SqlFeature::OracleGroupingAliases) == FeatureStatus::Available &&
      (source != target ||
       featureStatus(target, targetLanguage, SqlFeature::OracleGroupingAliases) != FeatureStatus::Available);
  const bool legacySqlServer = dialectSpecFor(target).isFamily(DialectFamily::SqlServer) &&
      featureStatus(target, targetLanguage, SqlFeature::SqlServerDistinctComparison) == FeatureStatus::RequiresNewerVersion;
  const auto mappedName=[&](auto &name,SourceRange origin) {
    if(options.qualifiers.empty() || name.size()<2)return;
    const auto before=joinNames(name);
    mapName(name,options);
    change(Change::Qualifier,origin,before,joinNames(name));
  };
  const auto mappedType=[&](auto &type) {
    const auto before=typeSpelling(type);
    mapType(type,source,target,errors);
    change(Change::Type,type.origin,before,typeSpelling(type));
  };
  std::set<QueryId> portableValueTables;
  std::set<QueryId> portableSeriesBodies;
  if ((dialectSpecFor(source).isFamily(DialectFamily::Postgres) && dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) ||
      (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && dialectSpecFor(target).isFamily(DialectFamily::Postgres))) {
    for (auto &query : model.queries)
      for (auto &table : query.tables) {
        resolveIntegerSeries(model, query, table, targetLanguage, portableSeriesBodies, errors, change);
        if (!table.name.empty() || table.alias.empty() || table.columnAliases.empty() ||
            !table.query || table.query > model.queries.size()) continue;
        const auto &values = model.queries[table.query - 1];
        if (values.valuesQuery && !values.rows.empty() &&
            table.columnAliases.size() == values.rows.front().size() && portableIntegerValues(values))
          portableValueTables.insert(table.query);
      }
    if (!errors.empty()) return false;
    for (auto &query : model.queries)
      for (auto &value : query.expressions) {
        if (value.extraOrEmpty().rowBinding) {
          const auto &scope = model.at(value.extraOrEmpty().rowBinding->scope - 1);
          if (scope.tables.at(value.extraOrEmpty().rowBinding->table).integerSeries)
            issue(errors, value.origin, "a whole-row series reference needs an equivalent target composite type");
        }
        if (!dialectSpecFor(source).isFamily(DialectFamily::SqlServer) || value.kind != ExprKind::Name || value.name.empty() || !value.binding) continue;
        const auto &scope = model.at(value.binding->scope - 1);
        const auto &table = scope.tables.at(value.binding->table);
        if (!table.integerSeries) continue;
        if (value.name.size() > 1) value.name = {table.alias, "value"};
        else value.name.front() = "value";
      }
    if (!errors.empty()) return false;
  }
  const std::set<std::string> portableCalls = {
      "COUNT",      "SUM",         "MIN",         "MAX",
      "AVG",        "ABS",         "COALESCE",    "NULLIF",
      "LOWER",      "UPPER",       "CHAR_LENGTH", "CHARACTER_LENGTH",
      "ROW_NUMBER", "RANK",        "DENSE_RANK",  "LAG",
      "LEAD",       "FIRST_VALUE", "LAST_VALUE", "GROUPING"};
  const auto nullFirst = [](Dialect dialect, bool descending) {
    return defaultNullsFirst(dialect, descending);
  };
  auto preserveNullOrdering = [&](const ModelStatement &query, auto &ordering, SourceRange origin) {
    if (family)
      return;
    for (auto &order : ordering) {
      if constexpr (std::is_same_v<std::decay_t<decltype(order)>, OrderItem>) {
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && query.tables.size() == 1 && query.tables.front().integerSeries &&
            query.groupingSets.empty() && !query.setOperation) {
          const auto &key = query.expressions.at(order.expression);
          const auto &value = key.outputColumn ? query.expressions.at(query.projections.at(*key.outputColumn).expression) : key;
          const bool seriesColumn = value.kind == ExprKind::Name && value.binding &&
                                    value.binding->scope == query.id && value.binding->table == 0;
          const bool wildcardPosition = query.projections.size() == 1 &&
              query.expressions.at(query.projections.front().expression).kind == ExprKind::Star &&
              exactSignedIntegerLiteral(query, order.expression, false) == 1;
          if (seriesColumn || wildcardPosition) {
            if (!order.nulls.empty()) change(Change::NullOrdering, origin, "NULLS " + order.nulls, "non-null series key");
            order.nulls.clear();
            continue;
          }
        }
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Db2) && order.nulls.empty()) {
        issue(errors, origin, "Db2 default NULL ordering depends on the server; specify NULLS FIRST or NULLS LAST");
        continue;
      }
      const auto explicitBefore = !order.nulls.empty();
      const auto desired =
          order.nulls.empty()
              ? (nullFirst(source, order.descending) ? "FIRST" : "LAST")
              : order.nulls;
      const bool explicitNulls = targetSupportsExplicitNullOrdering(target);
      if (explicitNulls) {
        if (!order.nulls.empty() || dialectSpecFor(target).isFamily(DialectFamily::Db2) || nullFirst(source, order.descending) != nullFirst(target, order.descending))
          order.nulls = desired;
      } else if (desired ==
                 (nullFirst(target, order.descending) ? "FIRST" : "LAST"))
        order.nulls.clear();
      else
        issue(errors, origin,
              "target cannot preserve NULL ordering without "
              "duplicating/retyping ordering expressions");
      const auto explicitAfter = !order.nulls.empty();
      if (explicitBefore != explicitAfter)
        change(Change::NullOrdering,origin,
               desired+(explicitBefore?" (explicit)":" (default)"),
               desired+(explicitAfter?" (explicit)":" (default)"));
    }
  };
  auto preserveExclusion=[&](WindowSpec &spec,SourceRange origin) {
    if(spec.exclusion==WindowExclusion::None || targetSupportsWindowExclusion(target))return;
    if(spec.exclusion==WindowExclusion::NoOthers) {
      spec.exclusion=WindowExclusion::None;
      change(Change::WindowExclusion,origin,"EXCLUDE NO OTHERS","default frame exclusion");
    }
    else issue(errors,origin,"target has no supported equivalent for window EXCLUDE; frame subtraction is not an exact NULL / peer / aggregate rewrite");
  };
  std::vector<std::optional<bool>> exactSetArms(model.queries.size());
  canonicalizeCrossDialectExpressions(model, source, targetCaps, change);
  for (auto &q : model.queries) {
    if (portableSeriesBodies.count(q.id)) continue;
    if (options.language.shouldStop && options.language.shouldStop()) {
      errors.push_back(
          {DiagnosticCode::Stopped, q.origin, "conversion cancelled"});
      return false;
    }
    const std::function<void(std::vector<std::string> &, SourceRange)> mappedNameFn =
        [&](std::vector<std::string> &name, SourceRange origin) { mappedName(name, origin); };
    const std::function<void(BasicTypeSpec<std::vector<std::string>> &)> mappedTypeFn =
        [&](BasicTypeSpec<std::vector<std::string>> &type) { mappedType(type); };
    conversion_ddl_detail::LowerStatementContext ddlRewriteCtx{
        model, q, source, target, options, errors, change, targetLanguage,
        activeFidelity, exactSetArms, family, explicitGrouping, portableMode,
        useCanonicalMatrix, mappedNameFn, mappedTypeFn};
    if (!conversion_ddl_detail::rewriteStatementPreChecks(ddlRewriteCtx)) return false;
    const bool dmSource = model.sourceExtension == SqlExtension::Dameng;
    const bool convertLiteralNulls = (dialectSpecFor(source).isFamily(DialectFamily::Oracle) || dialectSpecFor(source).isFamily(DialectFamily::SqlServer)) &&
        dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
        (dmSource || model.sourceExtension == SqlExtension::None) && targetLanguage.extension == SqlExtension::None;
    const auto nativeNulls = convertLiteralNulls && dialectSpecFor(source).isFamily(DialectFamily::Oracle)
                                 ? oracleNullTransfers(model, q) : std::vector<bool>{};
    const auto transferableNull = [&](const ModelExpression &e) {
      const auto id = static_cast<std::size_t>(&e - q.expressions.data());
      return id < nativeNulls.size() && nativeNulls[id];
    };
    const auto decodeToCase = [&](const ModelExpression &e) {
      return convertLiteralNulls && dialectSpecFor(source).isFamily(DialectFamily::Oracle) && e.kind == ExprKind::Call &&
          e.name.size() == 1 && asciiUpper(e.name.front()) == "DECODE" &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && !e.routineResolved;
    };
    // A projected literal has no enclosing operator with additional
    // coercions. Nested queries and set operands can impose another type.
    std::vector<bool> projectedTemporal;
    std::set<ExprId> consumedConstructors;
    const bool wideOffsets = options.language.sqlServerMajor && options.language.sqlServerAtLeast(17);
    const bool nativeOracle = dialectSpecFor(source).isFamily(DialectFamily::Oracle) && model.sourceExtension == SqlExtension::None;
    const bool nativeTsql = dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && model.sourceExtension == SqlExtension::None;
    const bool nativeMySql = dialectSemanticTraits(model.sourceProfile(q)).isNativeMySql;
    if ((dmSource || nativeOracle || nativeTsql || nativeMySql) &&
        dialectSpecFor(target).isFamily(DialectFamily::Postgres) && targetLanguage.extension == SqlExtension::None &&
        model.size() == 1 && !q.setOperation && q.kind == StatementKind::Select) {
      for (const auto &column : q.projections) {
        const auto id = column.expression;
        const auto &literal = q.expressions.at(id);
        if (nativeOracle && literal.kind == ExprKind::Call &&
            (oracleCalendarDate(model, q, literal) || oracleRoundedNumber(model, q, literal))) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = true;
          for (const auto arg : literal.operands) projectedTemporal.at(arg) = true;
          continue;
        }
        if (nativeTsql || nativeMySql) {
          if (literal.kind != ExprKind::Call) continue;
          const auto built = nativeTsql ? sqlServerConstructedValue(model, q, literal, wideOffsets) : std::nullopt;
          if (nativeTsql ? (built && built->mapsToPostgres()) || sqlServerCalendarInteger(model, q, literal) :
              (mySqlCalendarInteger(model, q, literal) || mySqlCalendarDate(model, q, literal))) {
            if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
            projectedTemporal[id] = true;
            // A proven calendar projection consumes these literal inputs.
            // Never convert an unsupported timestamp independently.
            for (const auto arg : literal.operands) {
              projectedTemporal.at(arg) = true;
              // Preserve the whole proven constructor subtree until its
              // projection is rewritten, including DATETRUNC over EOMONTH.
              if (nativeTsql && q.expressions.at(arg).kind == ExprKind::Call) {
                std::vector<ExprId> pending{arg};
                while (!pending.empty()) {
                  const auto next = pending.back();
                  pending.pop_back();
                  if (!consumedConstructors.insert(next).second) continue;
                  for (const auto part : q.expressions.at(next).operands)
                    if (q.expressions.at(part).kind == ExprKind::Call) pending.push_back(part);
                }
              }
            }
          }
          continue;
        }
        if (dmSource && literal.kind == ExprKind::Call &&
            (damengTemporalValue(model, q, literal) ||
             (literal.name.size() == 1 && (literal.name.front() == "DATEPART" || literal.name.front() == "DATE_PART" ||
                                           literal.name.front() == "TIMESTAMPDIFF") &&
              damengCalendarInteger(model, q, literal)))) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = true;
          for (const auto arg : literal.operands) {
            projectedTemporal.at(arg) = true;
            if (q.expressions.at(arg).kind == ExprKind::TypedLiteral) consumedConstructors.insert(arg);
          }
          continue;
        }
        if (const auto dates = damengDayDifference(model, q, literal)) {
          if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
          projectedTemporal[id] = projectedTemporal[dates->minuend] = projectedTemporal[dates->subtrahend] = true;
          continue;
        }
        if (literal.kind != ExprKind::Interval && !(dmSource && portableDamengTemporalLiteral(model, literal))) continue;
        if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
        projectedTemporal[id] = true;
      }
    }
    const bool nativePgCalendar = dialectSemanticTraits(model.sourceProfile(q)).isNativePostgres;
    if (nativePgCalendar && dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && targetLanguage.extension == SqlExtension::None &&
        model.size() == 1 && !q.setOperation && q.kind == StatementKind::Select) {
      for (const auto &column : q.projections) {
        const auto &call = q.expressions.at(column.expression);
        if (!postgresCalendarInteger(model, q, call)) continue;
        if (projectedTemporal.empty()) projectedTemporal.resize(q.expressions.size());
        projectedTemporal[column.expression] = true;
        for (const auto id : call.operands) projectedTemporal.at(id) = true;
      }
    }
    const auto transferableTemporal = [&](const ModelExpression &e) {
      const auto id = static_cast<std::size_t>(&e - q.expressions.data());
      return id < projectedTemporal.size() && projectedTemporal[id];
    };
    if (model.sourceExtension == SqlExtension::Dameng &&
        targetLanguage.extension != SqlExtension::Dameng) {
      if ((!portableMode && q.kind != StatementKind::Select) || q.hierarchy || !q.rowLocks.empty())
        issue(errors, q.origin, "Dameng conversion of writes, hierarchy or locking requires native semantic mapping");
      if (q.limitUnit == RowLimitUnit::Percent || (q.limitWithTies && q.orderBy.empty()))
        issue(errors, q.origin, "Dameng TOP percent or unordered ties requires native row-selection semantics");
      for (const auto &expression : q.expressions) {
        const bool pseudocolumn = expression.kind == ExprKind::Name && expression.name.size() == 1 &&
            (expression.name.front() == "ROWNUM" || expression.name.front() == "ROWID");
        const bool unmappedCall = !portableMode && expression.kind == ExprKind::Call &&
            !transferableTemporal(expression) &&
            !decodeToCase(expression) &&
            !transferableNull(expression) &&
            !(convertLiteralNulls && (literalNullChoice(model.sourceProfile(), q, expression) ||
                                       integerExtremum(model.sourceProfile(q), q, expression)));
        if (expression.kind == ExprKind::TypedLiteral) {
          if (!transferableTemporal(expression))
            issue(errors, expression.origin, "Dameng temporal conversion requires a direct ISO literal projection "
                  "in the Gregorian range without a zone and at most six fractional digits, targeting PostgreSQL");
          continue;
        }
        if ((!portableMode && expression.castType) || unmappedCall || pseudocolumn)
          issue(errors, expression.origin, "Dameng casts, routines and pseudocolumns require an explicit type mapping");
      }
    }
    if (source != target) {
      bool convertedRowsRange = false;
      if (q.rowNumberRange) {
        const auto range = *q.rowNumberRange;
        auto &firstValue = q.expressions.at(range.first);
        auto &lastValue = q.expressions.at(range.last);
        const auto first = exactSignedIntegerLiteral(q, range.first, false);
        const auto last = exactSignedIntegerLiteral(q, range.last, false);
        if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
            targetLanguage.extension == SqlExtension::None && q.kind == StatementKind::Select &&
            !q.orderBy.empty() && first && last && *first >= 1 && *last >= *first &&
            firstValue.kind == ExprKind::Number && lastValue.kind == ExprKind::Number) {
          const auto offset = *first - 1;
          const auto count = *last - *first + 1;
          change(Change::Pagination, range.origin, "ROWS " + firstValue.value + " TO " + lastValue.value,
                 "LIMIT " + std::to_string(count) + " OFFSET " + std::to_string(offset));
          firstValue.value = std::to_string(offset);
          lastValue.value = std::to_string(count);
          q.offset = range.first;
          q.limit = range.last;
          q.limitSyntax = LimitSyntax::LimitOffset;
          q.rowNumberRange.reset();
          convertedRowsRange = true;
        } else {
          issue(errors, range.origin,
                "inclusive ROWS TO converts to PostgreSQL for an ordered SELECT with positive, ascending integer bounds");
        }
      }
      if ((dialectSpecFor(source).isFamily(DialectFamily::Firebird) || dialectSpecFor(target).isFamily(DialectFamily::Firebird)) &&
          (q.kind == StatementKind::Update || q.kind == StatementKind::Delete) &&
          (q.limit || q.offset || !q.orderBy.empty()))
        issue(errors, q.origin, "ordered or bounded Firebird writes require explicit target row selection");
      if (dialectSpecFor(target).isFamily(DialectFamily::Firebird) && q.setOperation) {
        if (q.setOperation->kind != SetKind::Union)
          issue(errors, q.origin, "Firebird only supports the UNION set operator");
        for (const auto &order : q.orderBy) {
          const auto &key = q.expressions.at(order.expression);
          if (key.kind != ExprKind::Number || !key.outputColumn)
            issue(errors, key.origin, "Firebird UNION ordering requires an output column position");
        }
      }
      if (q.limitUnit == RowLimitUnit::Percent)
        issue(errors, q.origin, "Oracle percentage pagination requires matching percentage, offset and ties semantics");
      if (q.limit || q.offset) {
        const auto simple=[&](ExprId id) {
          if (!id) return true;
          const auto &bound=q.expressions.at(id);
          return bound.kind==ExprKind::Number && !bound.value.empty() &&
              bound.value.find_first_not_of("0123456789")==std::string::npos &&
              bool(exactSignedIntegerLiteral(q,id,false));
        };
        if (!simple(q.limit) || !simple(q.offset))
          issue(errors,q.origin,"non-literal, NULL or dynamic pagination requires an explicit numeric, null and target grammar mapping");
      }
      if (!convertedRowsRange && (q.limit || q.offset)) {
        const auto pagination = [&](Dialect dialect) -> std::string {
          return canonicalPaginationDescription(dialect, q.limit != 0, q.offset != 0, q.limitWithTies);
        };
        auto written=pagination(source);
        if(q.limitSyntax==LimitSyntax::CommaLimit)written="LIMIT offset, count";
        else if(q.limitSyntax==LimitSyntax::Top && model.sourceExtension == SqlExtension::Dameng)written="TOP";
        else if(q.limitSyntax==LimitSyntax::FirebirdFirstSkip)
          written=q.limit ? (q.offset ? "FIRST … SKIP" : "FIRST") : "SKIP";
        else if(q.limitSyntax==LimitSyntax::FirebirdRows)written="ROWS";
        else if(q.limitSyntax==LimitSyntax::Fetch) {
          if(q.limitWithTies)written="FETCH FIRST … WITH TIES";
          else if(q.offset && q.limit)written="OFFSET … ROWS FETCH NEXT";
          else written=q.limit?"FETCH NEXT":"OFFSET … ROWS";
        }
        change(Change::Pagination,q.origin,std::move(written),pagination(target));
      }
      if (q.limitWithTies) {
        const auto literal = [&](ExprId id) {
          const auto value = exactSignedIntegerLiteral(q, id, false);
          return value && *value >= 0;
        };
        const bool compatibleKeys = std::all_of(q.orderBy.begin(), q.orderBy.end(), [&](const auto &order) {
          const auto &key = q.expressions.at(order.expression);
          const auto id = key.outputColumn ? q.projections.at(*key.outputColumn).expression : order.expression;
          if (exactSignedIntegerLiteral(q, id, false)) return true;
          const auto &type = model.types.get(q.expressions.at(id).sqlType);
          return type.family == TypeFamily::Integer && type.bits && !type.arrayDimensions &&
                 type.unsignedInteger == false && type.opaqueName.empty();
        });
        if ((!dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::Oracle) && !dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) ||
            q.orderBy.empty() || !compatibleKeys || !literal(q.limit) || (q.offset && !literal(q.offset)) ||
            (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && (q.offset || q.setOperation)))
          issue(errors, q.origin, "WITH TIES requires matching ordered integer keys, literal bounds and target pagination");
      }
      if (std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) { return table.jsonTable != nullptr; }))
        issue(errors, q.origin, "JSON_TABLE path and conversion behavior require a native target implementation");
      for (const auto &cte : q.ctes) {
        if (cte.search) issue(errors, cte.search->origin, "CTE SEARCH requires native traversal order and record types");
        if (cte.cycle) issue(errors, cte.cycle->origin, "CTE CYCLE requires matching traversal termination and path types");
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Postgres) && q.recursiveWith) {
        // Lowering assigns query IDs to WITH definitions in dependency order.
        // The target receives that order when dropping the source RECURSIVE syntax.
        std::stable_sort(q.ctes.begin(), q.ctes.end(),
                         [](const auto &a, const auto &b) { return a.query < b.query; });
      }
      if(q.recursiveWith)
        change(Change::CteSyntax,q.origin,"WITH RECURSIVE","WITH");
      q.recursiveWith = false;
      if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && !dialectSpecFor(target).isFamily(DialectFamily::Oracle) &&
          std::any_of(q.relations.begin(), q.relations.end(), [](const auto &r) { return r.lateral; }))
        issue(errors, q.origin, "lateral scope and null extension are not mapped for this target dialect");
      if (q.valuesQuery) {
        if (portableValueTables.count(q.id)) {
          const auto before = q.sqlServerValueConstructor?"T-SQL table value constructor":"VALUES query";
          q.sqlServerValueConstructor = dialectSpecFor(target).isFamily(DialectFamily::SqlServer);
          change(Change::DerivedValues,q.origin,before,
                 q.sqlServerValueConstructor?"T-SQL table value constructor":"VALUES query");
        } else
          issue(errors, q.origin, "VALUES query conversion requires compatible column names and coercion");
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Postgres)) for (auto &cte : q.ctes) {
        if (cte.columns.empty() || cte.search || cte.cycle) continue;
        if (!cte.definition || !cte.definition->arityKnown || !cte.definition->complete) {
          issue(errors, q.origin, "target requires one alias per CTE column; all source output names must be known");
          continue;
        }
        if (cte.columns.size() == cte.definition->columns.size()) continue;
        std::set<std::string> names;
        std::vector<std::string> expanded;
        for (const auto &column : cte.definition->columns) {
          if (!names.insert(asciiUpper(column.name)).second) {
            issue(errors, q.origin, "cannot expand a partial CTE column list with potentially ambiguous names");
            break;
          }
          expanded.push_back(column.name);
        }
        if (expanded.size() == cte.definition->columns.size()) {
          change(Change::CteSyntax,q.origin,joinNames(cte.columns,", "),joinNames(expanded,", "));
          cte.columns = std::move(expanded);
        }
      }
      for (const auto &table : q.tables) {
        if (table.columnAliases.empty()) continue;
        if (!allowsDerivedColumnAliases(target))
          issue(errors, q.origin, "target does not support the derived column alias list");
        else if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
                 (!table.definition || !table.definition->arityKnown ||
                  table.definition->columns.size() != table.columnAliases.size()))
          issue(errors, q.origin, "target requires one derived alias per column; source has a partial alias list");
      }
      if (q.tableQuery == TableQuerySyntax::Only || q.tableQuery == TableQuerySyntax::IncludeDescendants)
        issue(errors, q.origin, "TABLE inheritance modifiers require an equivalent target inheritance model");
      if ((q.targetReference && q.targetReference->inheritance != TableInheritance::Default) ||
          std::any_of(q.tables.begin(), q.tables.end(),
                      [](const auto &table) { return table.inheritance != TableInheritance::Default; }))
        issue(errors, q.origin, "explicit relation inheritance requires matching parent/child scan semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return table.sampling.has_value(); }))
        issue(errors,q.origin,"TABLESAMPLE requires equivalent native sampling and seed semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) { return table.rowMatch.has_value(); }))
        issue(errors,q.origin,"MATCH_RECOGNIZE requires equivalent target row pattern semantics");
      if (std::any_of(q.tables.begin(),q.tables.end(),[](const auto &table) {
            return !table.integerSeries && (table.postgresFunction!=PostgresRowFunction::None || bool(table.postgresTableFunction));
          }))
        issue(errors,q.origin,"PostgreSQL set-returning function requires equivalent target row-source semantics");
      if (std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) {
            return !table.integerSeries && bool(table.sqlServerFunction);
          }))
        issue(errors, q.origin, "SQL Server table-valued function requires equivalent target row-source semantics");
      if(q.tableQuery==TableQuerySyntax::Table)
        change(Change::TableShorthand,q.origin,"TABLE relation","SELECT * FROM relation");
      q.tableQuery = TableQuerySyntax::None;
    }
    if (q.ext().oracleRoutineLink && (source != target || targetLanguage.extension != model.sourceExtension ||
                                !options.qualifiers.empty()))
      issue(errors, q.ext().oracleRoutineLink->origin, "remote modules require a database link and signature mapping");
    else if (q.ext().damengCall && (source != target || targetLanguage.extension != model.sourceExtension))
      issue(errors, q.origin, "Dameng module invocation requires a target signature and return-value policy");
    else if (!family && q.kind == StatementKind::Call)
      issue(errors, q.origin,
            "CALL/EXEC procedure calling conventions need signature/context "
            "mapping");
    bool upsertHandledByMatrix = false;
    if (useCanonicalMatrix && q.kind == StatementKind::Insert) {
      upsertHandledByMatrix = detail::applyCanonicalUpsertMatrix(
          q, source, target, change.statement, activeFidelity);
    }
    if (!family && !upsertHandledByMatrix &&
        std::any_of(q.conflicts.begin(), q.conflicts.end(), [](const ModelConflict &arm) {
          return arm.action != ConflictAction::None && arm.action != ConflictAction::Select;
        }))
      issue(errors, q.origin,
            "upsert conflict targets and unique-key behavior have no automatic "
            "equivalent");
    for (const auto &arm : q.conflicts) {
      if (targetLanguage.extension == SqlExtension::OpenGauss &&
          arm.action != ConflictAction::None && !isDuplicateKeyAction(arm.action) &&
          featureStatus(target, targetLanguage, SqlFeature::OpenGaussOnConflict) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, arm.origin, "ON CONFLICT requires openGauss 7 or later"});
      if (arm.action == ConflictAction::Select &&
          featureStatus(target, targetLanguage, SqlFeature::PostgresConflictSelect) != FeatureStatus::Available) {
        errors.push_back({dialectSpecFor(target).isFamily(DialectFamily::Postgres) ? DiagnosticCode::UnsupportedVersion :
                                                         DiagnosticCode::UnsupportedSyntax,
                          arm.actionRange, "atomic INSERT or SELECT requires a compatible PostgreSQL 19 target"});
      }
    }
    if (q.ext().mySqlDelayed && source == target && options.language.mySqlVersion && targetLanguage.mySqlVersion &&
        options.language.mySqlAtLeast(5, 7) != targetLanguage.mySqlAtLeast(5, 7))
      issue(errors, *q.ext().mySqlDelayed, "the target MySQL version changes whether DELAYED actually queues rows");
    if (q.ext().mySqlDelayed && source != target) {
      if (q.replaceExisting || !q.modifiers.empty() || !q.conflicts.empty() ||
          q.insertSource == InsertSource::Assignments || !dialectConversionTraits(target).supportsMySqlDelayedTarget ||
          !options.language.mySqlVersion || !options.language.mySqlAtLeast(5, 7))
        issue(errors, *q.ext().mySqlDelayed, "DELAYED needs a verified synchronous source with portable INSERT semantics");
      else {
        change(Change::LegacyInsertDelayed, *q.ext().mySqlDelayed, "INSERT DELAYED (legacy warning)", "INSERT");
        q.mutExt().mySqlDelayed.reset();
      }
    }
    if (source != target && q.replaceExisting)
      issue(errors, q.origin, "REPLACE requires explicit mapping of unique keys, delete triggers and insert defaults");
    if (q.ext().cockroachUpsert && !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachUpsert))
      issue(errors, *q.ext().cockroachUpsert,
            "CockroachDB UPSERT needs an explicit mapping for its primary key and omitted column defaults");
    if (q.ext().cockroachReturningNothing &&
        !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachReturningNothing))
      issue(errors, *q.ext().cockroachReturningNothing, "RETURNING NOTHING needs native CockroachDB write output");
    if (q.ext().postgresExplain && (!usesCoreSqlGrammar(model.sourceExtension) ||
                             !usesCoreSqlGrammar(targetLanguage.extension))) {
      if (source != target || model.sourceExtension != targetLanguage.extension)
        issue(errors, q.origin, "EXPLAIN requires the original product's plan semantics");
      else if (model.sourceExtension == SqlExtension::YugabyteDb &&
               featureStatus(target, targetLanguage, SqlFeature::YugabyteExplainPlanIds) == FeatureStatus::RequiresNewerVersion &&
               std::any_of(q.ext().postgresExplain->options.begin(), q.ext().postgresExplain->options.end(), [](const auto &option) {
                 return option.kind == PgExplainOptionKind::QueryIdentifier || option.kind == PgExplainOptionKind::PlanIdentifier;
               }))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "EXPLAIN QUERYID and PLANID require YugabyteDB 2025.2.3 or later"});
      if (q.ext().postgresExplain->sourceForIdentifiers && !options.qualifiers.empty())
        issue(errors, q.origin, "changing qualifiers would change the query and plan identifiers");
    }
    if (q.ext().oceanBaseExplain && (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.ext().oceanBaseExplain->origin, "OceanBase EXPLAIN requires matching tenant mode and plan output");
    if (q.ext().trinoExplain && !dialectConversionTraits(target).requiresNativeTrinoExplainAndDdl)
      issue(errors, q.ext().trinoExplain->origin, "Trino EXPLAIN requires native distributed, validation and analysis modes");
    if (q.ext().damengExplain && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, q.ext().damengExplain->origin, "Dameng EXPLAIN requires native plan output and persistence");
    if (q.ext().damengReadOnly && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, *q.ext().damengReadOnly, "Dameng FOR READ ONLY requires a target cursor policy");
    if (q.ext().firebirdUpsert && !dialectSpecFor(target).isFamily(DialectFamily::Firebird))
      issue(errors, q.ext().firebirdUpsert->origin, "Firebird UPDATE OR INSERT can update multiple NULL-matching rows");
    if (q.ext().firebirdReturning && !dialectSpecFor(target).isFamily(DialectFamily::Firebird))
      issue(errors, *q.ext().firebirdReturning, "Firebird RETURNING requires native row versions and affected-row output");
    if (q.ext().cockroachExplain) {
      if (!hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachExplain))
        issue(errors, q.origin, "CockroachDB EXPLAIN requires a target with equivalent plan semantics");
      else if (q.ext().cockroachExplain->mode == CockroachExplainMode::Fingerprint) {
        if (featureStatus(target, targetLanguage, SqlFeature::CockroachExplainFingerprint) == FeatureStatus::RequiresNewerVersion)
          errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                            "EXPLAIN (FINGERPRINT) requires CockroachDB 26.1 or later"});
        if (!options.qualifiers.empty())
          issue(errors, q.origin, "changing qualifiers would change the statement used for the fingerprint");
      }
    }
    if (q.systemTime && !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachHistoricalRead))
      issue(errors, q.expressions.at(q.systemTime).origin, "AS OF SYSTEM TIME requires a target with equivalent historical reads");
    if (dialectSpecFor(source).isFamily(DialectFamily::Sqlite) && source != target &&
        std::any_of(q.modifiers.begin(), q.modifiers.end(), [](const auto &modifier) {
          return modifier.rfind("OR ", 0) == 0;
        }))
      issue(errors, q.origin, "SQLite conflict algorithms require a target constraint and transaction policy");
    if (q.transaction && (source != target || (model.sourceExtension == SqlExtension::CockroachDb &&
                                               targetLanguage.extension != SqlExtension::CockroachDb)))
      issue(errors, q.origin, "transaction controls require explicit session, DDL and savepoint policy for the target");
    if (source != target && q.prepared)
      issue(errors, q.origin, "prepared statements require a target session and parameter-binding policy");
    if (source != target && q.role)
      issue(errors, q.origin, "MySQL role controls require a target account and privilege mapping");
    if (source != target && !mysqlFamily(target) &&
        (q.fixedJoinOrder || std::any_of(q.relations.begin(), q.relations.end(),
                                        [](const auto &relation) { return relation.fixedOrder; })))
      issue(errors, q.origin, "fixed join order has no equivalent directive in the target dialect");
    if (dialectSpecFor(source).isFamily(DialectFamily::Sqlite) && source != target &&
        std::any_of(q.relations.begin(), q.relations.end(), [](const auto &relation) {
          return relation.left && ((relation.comma && (relation.condition || !relation.usingColumns.empty())) ||
              (!relation.natural && relation.join != JoinKind::Cross && !relation.condition && relation.usingColumns.empty()));
        }))
      issue(errors, q.origin, "SQLite comma joins and omitted join conditions require a target rewrite");
    if (source != target && std::any_of(q.conflicts.begin(), q.conflicts.end(), [](const ModelConflict &arm) {
          return !arm.rowAlias.empty();
        }))
      issue(errors, q.origin, "MySQL incoming UPSERT row aliases require target conflict and assignment mapping");
    if (!family && (!q.returning.empty() || !q.returningInto.empty()))
      issue(errors, q.origin,
            "RETURNING/OUTPUT result and trigger semantics need explicit "
            "mapping");
    if (source!=target && q.ext().outputInto)
      issue(errors,q.ext().outputInto->origin,"OUTPUT INTO requires explicit mapping of its additional write target");
    const bool damengTarget = dialectSpecFor(target).isFamily(DialectFamily::Oracle) && targetLanguage.extension == SqlExtension::Dameng;
    if ((!family || dmSource != damengTarget) &&
        q.kind == StatementKind::Select && !q.setOperation) {
      if (targetCaps.requiresOneRowFrom && (dialectSpecFor(target).isFamily(DialectFamily::Oracle) || dialectSpecFor(target).isFamily(DialectFamily::Firebird)) &&
          !q.from && q.tables.empty()) {
        ModelTable dual;
        dual.name = dialectSpecFor(target).isFamily(DialectFamily::Firebird)
                        ? std::vector<std::string>{std::string(targetCaps.oneRowTable)}
                        : (damengTarget ? std::vector<std::string>{"DUAL"}
                                        : std::vector<std::string>{"SYS", "DUAL"});
        q.scope.tables.push_back({dual.name.back(), 0});
        q.tables.push_back(std::move(dual));
        ModelRelation leaf;
        leaf.table = 0;
        q.relations.push_back(leaf);
        q.from = RelationId(q.relations.size());
        change(Change::OneRowSource, q.origin, "SELECT",
               dialectSpecFor(target).isFamily(DialectFamily::Firebird) ? "SELECT … FROM RDB$DATABASE"
                                           : (damengTarget ? "SELECT … FROM DUAL" : "SELECT … FROM SYS.DUAL"));
      } else if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && !dialectSpecFor(target).isFamily(DialectFamily::Firebird) &&
                 q.tables.size() == 1 && !q.tables.front().query &&
                 q.tables.front().name == std::vector<std::string>{"RDB$DATABASE"}) {
        // This singleton may expose real system columns. Only remove it for
        // independent scalar queries without nested references.
        const bool independent = model.queries.size() == 1 && q.relations.size() == 1 &&
            !q.tables.front().sampling && std::none_of(q.expressions.begin(), q.expressions.end(),
                [](const auto &e) { return e.kind == ExprKind::Star || e.kind == ExprKind::Name; });
        if (!independent) {
          issue(errors, q.origin, "RDB$DATABASE references require a target system catalog mapping");
        } else if (dialectSpecFor(target).isFamily(DialectFamily::Oracle)) {
          q.tables.front().name = damengTarget ? std::vector<std::string>{"DUAL"}
                                               : std::vector<std::string>{"SYS", "DUAL"};
          change(Change::OneRowSource, q.origin, "FROM RDB$DATABASE",
                 damengTarget ? "FROM DUAL" : "FROM SYS.DUAL");
        } else {
          q.tables.clear();
          q.scope.tables.clear();
          q.relations.clear();
          q.from = 0;
          change(Change::OneRowSource, q.origin, "FROM RDB$DATABASE", "SELECT without FROM");
        }
      } else if (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && !dialectSpecFor(target).isFamily(DialectFamily::Oracle) &&
                 q.tables.size() == 1 &&
                 (q.tables[0].name == std::vector<std::string>{"SYS", "DUAL"} ||
                  (dmSource && q.tables[0].name == std::vector<std::string>{"DUAL"}))) {
        const bool isUnqualifiedDual = q.tables[0].name.size() == 1;
        const bool references =
            std::any_of(q.expressions.begin(), q.expressions.end(),
                        [](const auto &e) {
                          return (e.kind == ExprKind::Name && !e.localSymbol) ||
                                 (e.kind == ExprKind::Star && !e.name.empty());
                        }) ||
            std::any_of(
                q.projections.begin(), q.projections.end(), [&](const auto &p) {
                  return q.expressions.at(p.expression).kind == ExprKind::Star;
                });
        if (!references) {
          q.tables.clear();
          q.relations.clear();
          q.from = 0;
          q.scope.tables.clear();
          change(Change::OneRowSource, q.origin,
                 isUnqualifiedDual ? "FROM DUAL" : "FROM SYS.DUAL",
                 "SELECT without FROM");
        }
      } else if (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && dialectSpecFor(target).isFamily(DialectFamily::Oracle) && q.tables.size() == 1) {
        if (!dmSource && damengTarget &&
            q.tables[0].name == std::vector<std::string>{"SYS", "DUAL"}) {
          q.tables[0].name = {"DUAL"};
          change(Change::OneRowSource, q.origin, "FROM SYS.DUAL", "FROM DUAL");
        } else if (dmSource && !damengTarget &&
                   q.tables[0].name == std::vector<std::string>{"DUAL"}) {
          q.tables[0].name = {"SYS", "DUAL"};
          change(Change::OneRowSource, q.origin, "FROM DUAL", "FROM SYS.DUAL");
        }
      }
    }
    if (dialectSemanticTraits(source).isMySqlFamily && model.sourceExtension == SqlExtension::None &&
        dialectSpecFor(target).isFamily(DialectFamily::Postgres) && targetLanguage.extension == SqlExtension::None)
      lowerMySqlConditionals(model, q, std::min(options.language.limits.nodes, targetLanguage.limits.nodes),
                             errors, change);
    if (!family && (mysqlFamily(source) || dialectSpecFor(source).isFamily(DialectFamily::Sqlite)) &&
        (dialectSpecFor(target).isFamily(DialectFamily::Postgres) || dialectSpecFor(target).isFamily(DialectFamily::Oracle) ||
         dialectSpecFor(target).isFamily(DialectFamily::SqlServer))) {
      auto condition = [&](ExprId id) {
        if (!id)
          return;
        const auto &e = q.expressions.at(id);
        if (e.type != ValueType::Boolean && e.type != ValueType::Null)
          issue(errors, e.origin,
                "truth-value coercion requires an explicit predicate rewrite "
                "for the target dialect");
      };
      condition(q.where);
      condition(q.having);
      for (const auto &arm : q.conflicts) {
        condition(arm.where);
        condition(arm.targetWhere);
      }
      for (const auto &r : q.relations)
        condition(r.condition);
      if (q.ddl) {
        const auto &d = *q.ddl;
        condition(d.predicate);
        auto constraint = [&](const auto &k) { condition(k.check); };
        auto column = [&](const auto &col) {
          for (const auto &k : col.constraints)
            constraint(k);
        };
        for (const auto &col : d.definitions)
          column(col);
        for (const auto &k : d.constraints)
          constraint(k);
        for (const auto &a : d.actions) {
          if (a.column)
            column(*a.column);
          if (a.constraint)
            constraint(*a.constraint);
        }
      }
      for (const auto &e : q.expressions) {
        if ((e.kind == ExprKind::Binary &&
             (e.value == "AND" || e.value == "OR")) ||
            (e.kind == ExprKind::Unary && e.value == "NOT"))
          for (auto id : e.operands)
            condition(id);
        if (e.kind == ExprKind::Case && e.value == "searched")
          for (std::size_t i = 0; i + 1 < e.operands.size(); i += 2)
            condition(e.operands[i]);
        if (e.kind == ExprKind::AggregateFilter && e.operands.size() == 2)
          condition(e.operands[1]);
      }
    }
    if (q.target && !q.target->oracleDatabaseLink)
      mappedName(q.target->name, q.origin);
    if (q.targetReference) {
      if (!q.targetReference->oracleDatabaseLink) mappedName(q.targetReference->name, q.origin);
      if (q.targetReference->oracleDatabaseLink &&
          (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, q.targetReference->oracleDatabaseLink->origin,
              "Oracle remote DML targets require a target database link mapping");
    }
    if (source != target && q.targetReference && !q.targetReference->sqlServerHints.empty())
      issue(errors, q.targetReference->sqlServerHints.front().origin,
            "SQL Server target hints require native locking and access-path semantics");
    std::vector<ModelExpression> appended;
    const auto targetNodeLimit = std::min(options.language.limits.nodes, targetLanguage.limits.nodes);
    TrinoUnnestExpressions portableUnnest{appended, targetNodeLimit, {}, {}};
    for (auto &t : q.tables) {
      if (t.trinoUnnest && !dialectConversionTraits(target).requiresNativeTrinoExplainAndDdl) {
        const auto origin = t.trinoUnnest->syntax.origin;
        if (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || !usesCoreSqlGrammar(targetLanguage.extension))
          issue(errors, origin, "Trino UNNEST requires a target with verified array and ordinality semantics");
        else if (!targetLanguage.postgresAtLeast(10))
          errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                            "the array zip mapping requires a PostgreSQL 10 or later target profile"});
        else if (const auto lowering = lowerTrinoUnnestToPostgres(model, q, t, portableUnnest, errors);
                 lowering != TrinoUnnestLowering::Declined)
          change(Change::ArrayUnnest, origin, "Trino UNNEST",
                 lowering == TrinoUnnestLowering::RowArrays ? "one PostgreSQL array per ROW field with positional alignment" :
                 t.trinoUnnest->syntax.arguments.size() == 1 ? "pg_catalog.unnest with exact element type" :
                                                               "ROWS FROM with typed arrays and NULL padding");
      }
      if (t.oracleRowSource && (source != target || model.sourceExtension != targetLanguage.extension ||
                                !options.qualifiers.empty()))
        issue(errors, t.oracleRowSource->syntax.origin, "Oracle table functions and collections require native row-source semantics");
      if (source != target && t.definition && t.definition->postgresForeignServer)
        issue(errors, t.sourceNameOrigin, "PostgreSQL foreign table references require an explicit target mapping");
      if (t.oracleDatabaseLink &&
          (source != target || model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, t.oracleDatabaseLink->origin, "Oracle remote relations require a target database link mapping");
      if (source != target && t.oracleSynonym != OracleSynonymResolution::None)
        issue(errors, t.sourceNameOrigin, "Oracle synonym references require a native target or a resolved relation name");
      if (source != target && !t.partitionSelection.empty())
        issue(errors, t.partitionSelectionRange, "partition selection requires an explicit target mapping");
      if (t.cockroachHints && (source != target || targetLanguage.extension != SqlExtension::CockroachDb ||
                               model.sourceExtension != targetLanguage.extension || !options.qualifiers.empty()))
        issue(errors, t.cockroachHints->origin, "CockroachDB 表提示依赖原表和物理索引，不能自动改写");
      if (source != target && !t.indexHints.empty())
        issue(errors, t.indexHints.front().origin, "table index hints require the original dialect and physical indexes");
      if (source != target && !t.sqlServerHints.empty())
        issue(errors, t.sqlServerHints.front().origin, "SQL Server table hints require native locking and access-path semantics");
      if (!t.oracleDatabaseLink) mappedName(t.name, q.origin);
    }
    const bool countFilterTarget=dialectSpecFor(source).isFamily(DialectFamily::Postgres) && source == referenceEngineDialect(CoreReferenceEngine::Postgres) &&
        dialectConversionTraits(target).supportsCountFilterToCaseTarget;
    std::set<ExprId> windowBases;
    if (countFilterTarget || targetLanguage.extension == SqlExtension::Dameng)
      for(const auto& value:q.expressions)
      if(value.kind==ExprKind::Window && !value.operands.empty())
        windowBases.insert(value.operands.front());
    std::set<ExprId> transferredWindowCalls, transferredWindows;
    const bool postgresOracleWindow = (dialectSpecFor(source).isFamily(DialectFamily::Postgres) && dialectSpecFor(target).isFamily(DialectFamily::Oracle)) ||
                                      (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && dialectSpecFor(target).isFamily(DialectFamily::Postgres));
    if (postgresOracleWindow && usesCoreSqlGrammar(model.sourceExtension))
      for (std::size_t i = 1; i < q.expressions.size(); ++i) {
        auto &window = q.expressions[i];
        if (window.kind != ExprKind::Window || !window.extraOrEmpty().window || window.operands.empty() ||
            (!window.extraOrEmpty().windowNullTreatment && !window.extraOrEmpty().windowValuePosition))
          continue;
        const auto status = featureStatus(target, targetLanguage, SqlFeature::WindowNullTreatment);
        if (window.extraOrEmpty().windowNullTreatment && window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore &&
            status != FeatureStatus::Available) {
          errors.push_back({status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                                                                         DiagnosticCode::UnsupportedSyntax,
                            window.extraOrEmpty().windowNullTreatment->origin,
                            "target must support IGNORE NULLS to preserve the navigation result"});
        } else if (const auto reason = windowTransferRefusal(model, q, window, target)) {
          issue(errors, window.origin, std::string("cannot convert this navigation window: ") + reason);
        } else {
          if (window.extraOrEmpty().windowValuePosition && window.extraOrEmpty().windowValuePosition->direction == WindowValuePosition::Last) {
            const auto origin = window.extraOrEmpty().windowValuePosition->origin;
            if (!dialectSpecFor(source).isFamily(DialectFamily::Oracle) || !hasTotalWindowOrder(q, window)) {
              issue(errors, origin, "NTH_VALUE FROM LAST requires ORDER BY to cover a verified primary key on one table");
              continue;
            }
            reverseWindowFrame(window);
            change(Change::WindowValuePosition, origin, "FROM LAST", "reversed ORDER BY and ROWS frame");
            window.extraMut().windowValuePosition.reset();
          }
          transferredWindowCalls.insert(window.operands.front());
          transferredWindows.insert(static_cast<ExprId>(i));
        }
      }
    std::optional<std::vector<bool>> predicateContext;
    const bool postgresComparisonMayBeShadowed = dialectSpecFor(source).isFamily(DialectFamily::Postgres) && source != target &&
        !postgresCatalogOperatorsFirst(q.context);
    const bool needsStandardSqlServerNulls = source != target &&
        ((dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && q.context.sqlServerAnsiNulls != true) ||
         (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && targetLanguage.sqlServerAnsiNulls != true));
    std::unordered_set<ExprId> matrixRewrittenIds;
    if (useCanonicalMatrix) {
      detail::applyCanonicalFunctionMatrix(
          model, q, source, target, {target, targetLanguage.extension},
          change.statement, targetNodeLimit, errors, matrixRewrittenIds, activeFidelity);
    }
    {
      LowerQueryExpressionsContext exprCtx{
          model, q, source, target, options, errors, change, targetLanguage,
          family, nativeOracle, nativeTsql, nativeMySql, nativePgCalendar,
          dmSource, legacySqlServer, firebirdPrecisionEpochChange, convertLiteralNulls,
          wideOffsets, targetNodeLimit, countFilterTarget, postgresOracleWindow,
          postgresComparisonMayBeShadowed, needsStandardSqlServerNulls, predicateContext,
          windowBases, transferredWindowCalls, transferredWindows, matrixRewrittenIds,
          portableCalls, appended, consumedConstructors, portableUnnest,
          [&](const ModelStatement &qq, std::vector<WindowOrdering> &ord, SourceRange orig) {
            preserveNullOrdering(qq, ord, orig);
          },
          [&](WindowSpec &ws, SourceRange orig) { preserveExclusion(ws, orig); },
          transferableTemporal, transferableNull,
          decodeToCase, mappedName, convertCast};
      rewriteQueryExpressions(exprCtx);
    }
    q.expressions.insert(q.expressions.end(),std::make_move_iterator(appended.begin()),std::make_move_iterator(appended.end()));
    bool expandedGroupByAll = false;
    if (oracleSource && q.groupByAll && !nativeOracleGroupingAll) {
      if (!q.ext().oracleGroupingKeysResolved) {
        issue(errors, q.origin, "GROUP BY ALL requires a proven SELECT expansion and routine kinds before conversion");
      } else if (q.expressions.size() + q.groupBy.size() > targetLanguage.limits.nodes) {
        errors.push_back({DiagnosticCode::ResourceLimit, q.origin, "GROUP BY ALL rewrite exceeds the expression budget"});
      } else {
        // Keep SELECT expressions independent of any target grouping-key rewrite.
        for (auto &key : q.groupBy) {
          auto expression = q.expressions.at(key);
          key = static_cast<ExprId>(q.expressions.size());
          q.expressions.push_back(std::move(expression));
        }
        q.groupByAll = false;
        expandedGroupByAll = true;
        change(Change::GroupingAll, q.origin, "GROUP BY ALL",
               q.groupBy.empty() ? "no explicit grouping key" : std::to_string(q.groupBy.size()) + " explicit grouping keys");
      }
    }
    if (!family || inlineOracleAliases || (oracleSource && !q.groupBy.empty())) {
      auto aliases = [&](ExprId root, bool inspectNested) {
        std::vector<ExprId> work;
        if (root)
          work.push_back(root);
        std::set<ExprId> seen;
        while (!work.empty()) {
          const auto id = work.back();
          work.pop_back();
          if (!id || id >= q.expressions.size() || !seen.insert(id).second)
            continue;
          auto &e = q.expressions[id];
          if (e.outputColumn && *e.outputColumn < q.projections.size()) {
            const auto index = *e.outputColumn;
            const auto ref = q.projections[index].expression;
            if (ref == id) {
              issue(errors, e.origin, "cyclic output alias reference");
              continue;
            }
            const auto origin = e.origin;
            const auto &replacement = q.expressions.at(ref);
            const bool positional = e.kind == ExprKind::Number || (oracleSource && oracleGroupingNumericLiteral(q, id));
            change(positional ? Change::GroupingPosition : Change::GroupingAlias, origin,
                   positional ? "position " + std::to_string(index + 1) : joinNames(e.name),
                   replacement.kind == ExprKind::Name ? joinNames(replacement.name) :
                                                        "SELECT expression " + std::to_string(index + 1));
            e = replacement;
            e.origin = origin;
          } else if (e.kind == ExprKind::Name && !e.binding && !e.localSymbol &&
                     e.name.size() == 1 &&
                     std::any_of(q.projections.begin(), q.projections.end(),
                                 [&](const auto &p) {
                                   return !p.alias.empty() &&
                                          p.alias == e.name[0];
                                 }))
            issue(errors, e.origin,
                  "column/output-alias precedence needs complete source "
                  "metadata before conversion");
          if (inspectNested)
            work.insert(work.end(), e.operands.begin(), e.operands.end());
        }
      };
      const bool targetGroupAlias = mysqlFamily(target) ||
                                    dialectSpecFor(target).isFamily(DialectFamily::Postgres) ||
                                    dialectSpecFor(target).isFamily(DialectFamily::Sqlite);
      const bool targetHavingAlias =
          mysqlFamily(target) || dialectSpecFor(target).isFamily(DialectFamily::Sqlite);
      for (auto id : q.groupBy) {
        if (q.groupByAll) break;
        const bool oraclePosition = oracleSource && q.context.oracleGroupByPositionEnabled &&
                                    oracleGroupingPosition(q, id).has_value();
        if (oraclePosition && !q.expressions.at(id).outputColumn) {
          issue(errors, q.expressions.at(id).origin, "Oracle GROUP BY position needs an expanded SELECT list");
          continue;
        }
        if (!expandedGroupByAll && ((!targetGroupAlias && !family) || inlineOracleAliases || oraclePosition)) {
          const auto &e = q.expressions.at(id);
          if ((mysqlFamily(source) || dialectSpecFor(source).isFamily(DialectFamily::Postgres) ||
               dialectSpecFor(source).isFamily(DialectFamily::Sqlite)) &&
              e.kind == ExprKind::Number && !e.outputColumn)
            issue(errors, e.origin,
                  "GROUP BY position needs a known expanded SELECT shape "
                  "before conversion");
          aliases(id, true);
        }
        if (!oracleSource || !oracleGroupingNumericLiteral(q, id)) continue;
        const auto group = q.expressions.at(id);
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
          issue(errors, group.origin, "SQL Server needs a row-dependent GROUP BY key or a separate aggregate rewrite");
          continue;
        }
        if (q.expressions.size() + 2 > targetLanguage.limits.nodes) {
          errors.push_back({DiagnosticCode::ResourceLimit, group.origin, "grouping value rewrite exceeds the expression budget"});
          continue;
        }
        // A bare number can denote a SELECT ordinal. A computed constant
        // preserves the value without depending on target session settings.
        const auto value = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(group);
        ModelExpression zero;
        zero.kind = ExprKind::Number;
        zero.origin = group.origin;
        zero.value = "0";
        const auto zeroId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(zero));
        auto &expression = q.expressions.at(id);
        expression.kind = ExprKind::Binary;
        expression.value = "+";
        expression.operands = {value, zeroId};
        const auto literal = group.kind == ExprKind::Unary ?
            group.value + q.expressions.at(group.operands.front()).value : group.value;
        change(Change::GroupingPosition, group.origin, literal, literal + " + 0");
      }
      if ((!targetHavingAlias && !family) || inlineOracleAliases || expandedGroupByAll)
        aliases(q.having, true);
    }
    if (!q.distinctSelection) preserveNullOrdering(q, q.orderBy, q.origin);
    if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && !q.namedWindows.empty()) {
      for (const auto &window : q.namedWindows)
        change(Change::WindowDeclaration, window.origin, "WINDOW " + window.name, "resolved inline OVER specification");
      q.namedWindows.clear();
    }
    for (auto &window : q.namedWindows) {
      preserveNullOrdering(q, window.specification.ordering, window.origin);
      preserveExclusion(window.specification,window.origin);
    }
    conversion_ddl_detail::rewriteStatementDdl(ddlRewriteCtx);
  }
  if (!errors.empty())
    return false;
  model.sourceDialect = target;
  model.sourceExtension = targetLanguage.extension;
  if (options.targetLanguage && dialectSemanticTraits(target).isMySqlFamily) {
    model.mysqlNoBackslashEscapes = options.targetLanguage->mysqlNoBackslashEscapes;
    model.mysqlPipesAsConcat = options.targetLanguage->mysqlPipesAsConcat;
  }
  return true;
}
bool lowerTarget(ModelProgram &model, Dialect target, const ConversionOptions &options,
                 std::vector<Diagnostic> &errors) {
  return lowerTarget(model,target,options,errors,ConversionChanges{},nullptr);
}
bool lowerTypeTarget(BasicTypeSpec<std::vector<std::string>> &type,
                     Dialect source, Dialect target,
                     std::vector<Diagnostic> &errors, bool portable) {
  if (portable && !sameFamily(source, target) && type.name.size() == 1 &&
      type.anchor == TypeAnchor::None && type.arrayDimensions == 0 &&
      !type.intervalType && !type.sqlServerXml) {
    const std::string upper = asciiUpper(type.name.front());
    auto setType = [&](std::string mapped, bool clearArgs = false,
                       bool clearLenSemantics = true) {
      type.name = {std::move(mapped)};
      type.nameQuoted = {false};
      if (clearArgs) type.arguments.clear();
      if (clearLenSemantics) type.lengthSemantics.reset();
    };
    const bool sourceOracleLike = dialectSpecFor(source).isFamily(DialectFamily::Oracle);
    const bool targetOracleLike = dialectSpecFor(target).isFamily(DialectFamily::Oracle);
    if (upper == "INT" || upper == "INTEGER" || upper == "PLS_INTEGER" ||
        upper == "BINARY_INTEGER") {
      if (targetOracleLike) {
        setType("NUMBER", true);
        type.arguments.push_back(TypeArgument{TokenKind::Number, "10"});
        return true;
      }
      setType("INTEGER", true);
      return true;
    }
    if (upper == "SMALLINT" || upper == "BIGINT") {
      if (targetOracleLike) {
        setType("NUMBER", true);
        type.arguments.push_back(
            TypeArgument{TokenKind::Number, upper == "SMALLINT" ? "5" : "19"});
        return true;
      }
      setType(upper, true);
      return true;
    }
    if (upper == "NUMBER" || upper == "NUMERIC" || upper == "DECIMAL") {
      if (targetOracleLike) {
        setType("NUMBER", false);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::Postgres)) {
        setType("NUMERIC", false);
      } else {
        setType("DECIMAL", false);
      }
      return true;
    }
    if (upper == "VARCHAR2" || upper == "NVARCHAR2" || upper == "VARCHAR" ||
        upper == "NVARCHAR") {
      if (targetOracleLike) {
        setType(upper == "NVARCHAR" || upper == "NVARCHAR2" ? "NVARCHAR2"
                                                             : "VARCHAR2",
                false, false);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::Postgres)) {
        setType(type.arguments.empty() ? "TEXT" : "VARCHAR", false);
      } else if (dialectConversionTraits(target).usesMySqlDefaultVarcharAndDatetime) {
        setType("VARCHAR", false);
        if (type.arguments.empty()) {
          type.arguments.push_back(TypeArgument{TokenKind::Number, "255"});
        }
      } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
        setType(upper.front() == 'N' ? "NVARCHAR" : "VARCHAR", false);
      }
      return true;
    }
    if (upper == "CLOB" || upper == "NCLOB" || upper == "TEXT") {
      if (targetOracleLike) {
        setType(upper == "NCLOB" ? "NCLOB" : "CLOB", true);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::Postgres) || dialectConversionTraits(target).usesMySqlDefaultVarcharAndDatetime) {
        setType("TEXT", true);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
        setType(upper == "NCLOB" ? "NVARCHAR" : "VARCHAR", true);
        type.arguments.push_back(TypeArgument{TokenKind::Word, "MAX"});
      }
      return true;
    }
    if (sourceOracleLike && upper == "DATE") {
      if (dialectSpecFor(target).isFamily(DialectFamily::Postgres)) {
        setType("TIMESTAMP", true);
      } else if (dialectConversionTraits(target).usesMySqlDefaultVarcharAndDatetime) {
        setType("DATETIME", true);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
        setType("DATETIME2", true);
      }
      return true;
    }
    if (upper == "DATETIME" || upper == "DATETIME2" || upper == "TIMESTAMP") {
      if (dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetOracleLike) {
        setType("TIMESTAMP", false);
      } else if (dialectConversionTraits(target).usesMySqlDefaultVarcharAndDatetime) {
        setType("DATETIME", false);
      } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
        setType("DATETIME2", false);
      }
      return true;
    }
  }
  const auto count = errors.size();
  mapType(type, source, target, errors);
  return errors.size() == count;
}
} // namespace quesail::sql::compiler
