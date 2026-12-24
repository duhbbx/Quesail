#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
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
// Conversion can describe objects which have not been deployed. A supplied
// source catalog enriches known shapes/types, but absence is not an error.
// ScriptContext still checks declarations made explicitly in this script.
class ConversionCatalog final : public CatalogSnapshot {
  const CatalogSnapshot *base;
public:
  explicit ConversionCatalog(const CatalogSnapshot *snapshot) : base(snapshot) {}
  bool current() const override { return base && base->current(); }
  bool relationNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->relationNameEquals(a,b) : a==b;
  }
  bool columnNameEquals(std::string_view a, std::string_view b) const override {
    return base ? base->columnNameEquals(a,b) : a==b;
  }
  std::optional<TableDefinition> findTable(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findTable(names,name) : std::optional<TableDefinition>{};
  }
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &names,
      const std::vector<std::string> &name) const override {
    return current() ? base->findOracleSynonym(names, name) : std::optional<CatalogObjectDefinition>{};
  }
  bool tableLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &) const override { return false; }
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &names,
      const std::vector<std::string> &name, bool procedure) const override {
    return current() ? base->findRoutines(names,name,procedure) : std::vector<RoutineDefinition>{};
  }
  bool routineLookupComplete(const NameResolutionContext &,
      const std::vector<std::string> &,bool) const override { return false; }
};

bool rewriteJoinedDelete(ModelStatement &query, Dialect source, Dialect target,
                         const LanguageOptions &targetLanguage, const ConversionChanges &change) {
  return rewriteJoinedDeleteViaSpec(query, source, target, targetLanguage, change);
}
std::optional<std::string> convertSequence(ModelProgram &model, ModelStatement &query, ModelDdl &ddl,
    Dialect source, Dialect target, const LanguageOptions &targetLanguage, const ConversionChanges &change,
    bool portable = false) {
  return convertSequenceViaSpec(model, query, ddl, source, target, targetLanguage, change, portable);
}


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
struct TrinoUnnestExpressions {
  std::vector<ModelExpression> &appended;
  std::size_t nodeLimit;
  std::set<ExprId> arrayCasts;
  std::set<ExprId> binaryLiterals;
};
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
                 std::vector<FidelityEntry> *fidelityEntries = nullptr) {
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
    const bool nativeMySql = isExactReferenceEngine(model.sourceProfile(q), CoreReferenceEngine::MySql);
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
    const bool nativePgCalendar = isExactReferenceEngine(model.sourceProfile(q), CoreReferenceEngine::Postgres);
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
    if (q.oracleRoutineLink && (source != target || targetLanguage.extension != model.sourceExtension ||
                                !options.qualifiers.empty()))
      issue(errors, q.oracleRoutineLink->origin, "remote modules require a database link and signature mapping");
    else if (q.damengCall && (source != target || targetLanguage.extension != model.sourceExtension))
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
          return arm.action != ConflictClause::Action::None && arm.action != ConflictClause::Action::Select;
        }))
      issue(errors, q.origin,
            "upsert conflict targets and unique-key behavior have no automatic "
            "equivalent");
    for (const auto &arm : q.conflicts) {
      if (targetLanguage.extension == SqlExtension::OpenGauss &&
          arm.action != ConflictClause::Action::None && !isDuplicateKeyAction(arm.action) &&
          featureStatus(target, targetLanguage, SqlFeature::OpenGaussOnConflict) == FeatureStatus::RequiresNewerVersion)
        errors.push_back({DiagnosticCode::UnsupportedVersion, arm.origin, "ON CONFLICT requires openGauss 7 or later"});
      if (arm.action == ConflictClause::Action::Select &&
          featureStatus(target, targetLanguage, SqlFeature::PostgresConflictSelect) != FeatureStatus::Available) {
        errors.push_back({dialectSpecFor(target).isFamily(DialectFamily::Postgres) ? DiagnosticCode::UnsupportedVersion :
                                                         DiagnosticCode::UnsupportedSyntax,
                          arm.actionRange, "atomic INSERT or SELECT requires a compatible PostgreSQL 19 target"});
      }
    }
    if (q.mySqlDelayed && source == target && options.language.mySqlVersion && targetLanguage.mySqlVersion &&
        options.language.mySqlAtLeast(5, 7) != targetLanguage.mySqlAtLeast(5, 7))
      issue(errors, *q.mySqlDelayed, "the target MySQL version changes whether DELAYED actually queues rows");
    if (q.mySqlDelayed && source != target) {
      if (q.replaceExisting || !q.modifiers.empty() || !q.conflicts.empty() ||
          q.insertSource == InsertSource::Assignments || !dialectConversionTraits(target).supportsMySqlDelayedTarget ||
          !options.language.mySqlVersion || !options.language.mySqlAtLeast(5, 7))
        issue(errors, *q.mySqlDelayed, "DELAYED needs a verified synchronous source with portable INSERT semantics");
      else {
        change(Change::LegacyInsertDelayed, *q.mySqlDelayed, "INSERT DELAYED (legacy warning)", "INSERT");
        q.mySqlDelayed.reset();
      }
    }
    if (source != target && q.replaceExisting)
      issue(errors, q.origin, "REPLACE requires explicit mapping of unique keys, delete triggers and insert defaults");
    if (q.cockroachUpsert && !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachUpsert))
      issue(errors, *q.cockroachUpsert,
            "CockroachDB UPSERT needs an explicit mapping for its primary key and omitted column defaults");
    if (q.cockroachReturningNothing &&
        !hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachReturningNothing))
      issue(errors, *q.cockroachReturningNothing, "RETURNING NOTHING needs native CockroachDB write output");
    if (q.postgresExplain && (!usesCoreSqlGrammar(model.sourceExtension) ||
                             !usesCoreSqlGrammar(targetLanguage.extension))) {
      if (source != target || model.sourceExtension != targetLanguage.extension)
        issue(errors, q.origin, "EXPLAIN requires the original product's plan semantics");
      else if (model.sourceExtension == SqlExtension::YugabyteDb &&
               featureStatus(target, targetLanguage, SqlFeature::YugabyteExplainPlanIds) == FeatureStatus::RequiresNewerVersion &&
               std::any_of(q.postgresExplain->options.begin(), q.postgresExplain->options.end(), [](const auto &option) {
                 return option.kind == PgExplainOptionKind::QueryIdentifier || option.kind == PgExplainOptionKind::PlanIdentifier;
               }))
        errors.push_back({DiagnosticCode::UnsupportedVersion, q.origin,
                          "EXPLAIN QUERYID and PLANID require YugabyteDB 2025.2.3 or later"});
      if (q.postgresExplain->sourceForIdentifiers && !options.qualifiers.empty())
        issue(errors, q.origin, "changing qualifiers would change the query and plan identifiers");
    }
    if (q.oceanBaseExplain && (source != target || model.sourceExtension != targetLanguage.extension))
      issue(errors, q.oceanBaseExplain->origin, "OceanBase EXPLAIN requires matching tenant mode and plan output");
    if (q.trinoExplain && !dialectConversionTraits(target).requiresNativeTrinoExplainAndDdl)
      issue(errors, q.trinoExplain->origin, "Trino EXPLAIN requires native distributed, validation and analysis modes");
    if (q.damengExplain && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, q.damengExplain->origin, "Dameng EXPLAIN requires native plan output and persistence");
    if (q.damengReadOnly && targetLanguage.extension != SqlExtension::Dameng)
      issue(errors, *q.damengReadOnly, "Dameng FOR READ ONLY requires a target cursor policy");
    if (q.firebirdUpsert && !dialectSpecFor(target).isFamily(DialectFamily::Firebird))
      issue(errors, q.firebirdUpsert->origin, "Firebird UPDATE OR INSERT can update multiple NULL-matching rows");
    if (q.firebirdReturning && !dialectSpecFor(target).isFamily(DialectFamily::Firebird))
      issue(errors, *q.firebirdReturning, "Firebird RETURNING requires native row versions and affected-row output");
    if (q.cockroachExplain) {
      if (!hasFeatureGrammar({target, targetLanguage.extension}, SqlFeature::CockroachExplain))
        issue(errors, q.origin, "CockroachDB EXPLAIN requires a target with equivalent plan semantics");
      else if (q.cockroachExplain->mode == CockroachExplainMode::Fingerprint) {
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
    if (source!=target && q.outputInto)
      issue(errors,q.outputInto->origin,"OUTPUT INTO requires explicit mapping of its additional write target");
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
    if (isMySqlDialect(source) && model.sourceExtension == SqlExtension::None &&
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
    for (auto &e : q.expressions) {
      const ExprId exprIdx = static_cast<ExprId>(&e - q.expressions.data());
      if (matrixRewrittenIds.count(exprIdx))
        continue;
      if ((nativeMySql || nativePgCalendar || nativeOracle) &&
          e.kind == ExprKind::TypedLiteral && transferableTemporal(e)) continue;
      if (nativeOracle && source == target && targetLanguage.extension == SqlExtension::None &&
          !targetLanguage.oracleAtLeast(23) && e.kind == ExprKind::Call && !e.routineResolved &&
          e.name.size() == 1 && (e.nameQuoted.empty() || !e.nameQuoted.front()) &&
          oracleDirectedRounding(asciiUpper(e.name.front())) &&
          (e.argumentCount() == 2 || model.types.get(e.sqlType).flavor == "oracle-date"))
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "CEIL and FLOOR on datetime require Oracle 23 or later"});
      if (nativeOracle && (source != target || targetLanguage.extension != SqlExtension::None) &&
          e.kind == ExprKind::Call && e.name.size() == 1 && !e.routineResolved &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (oracleMonthFunction(name)) {
          issue(errors, e.origin, name + " depends on Oracle NLS_CALENDAR and month-end semantics");
          continue;
        }
        if (oracleRounding(name)) {
          const auto date = transferableTemporal(e) ? oracleCalendarDate(model, q, e) : std::nullopt;
          const auto number = !date && transferableTemporal(e) ? oracleRoundedNumber(model, q, e) : std::nullopt;
          if (!date && !number) {
            issue(errors, e.origin, name + " needs a direct projection with a proven Oracle date format or exact numeric scale");
            continue;
          }
          ModelExpression replacement;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.origin = e.origin;
          if (date) {
            // Oracle DATE stores the time of day, to whole seconds.
            type.name = {"TIMESTAMP"};
            type.arguments.push_back({TokenKind::Number, "0"});
            replacement.kind = ExprKind::TypedLiteral;
            replacement.value = *date;
            change(Change::DateLiteral, e.origin, name + "(...)", "TIMESTAMP(0) '" + *date + "'");
          } else {
            if (q.expressions.size() + appended.size() >= targetNodeLimit) {
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "numeric rewrite exceeds expression node limit"});
              continue;
            }
            type.name = {"NUMERIC"};
            ModelExpression value;
            value.origin = e.origin;
            value.kind = ExprKind::String;
            value.type = ValueType::String;
            value.value = *number;
            replacement.kind = ExprKind::Cast;
            replacement.type = ValueType::Decimal;
            replacement.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
            appended.push_back(std::move(value));
            change(Change::Type, e.origin, name + "(...)", "CAST('" + *number + "' AS NUMERIC)");
          }
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
      }
      if (nativePgCalendar && e.kind == ExprKind::Call && !e.name.empty() &&
          postgresCalendarFunction(asciiUpper(e.name.back()))) {
        if (target == source && targetLanguage.extension == SqlExtension::None) {
          const auto since = postgresCalendarVersion(asciiUpper(e.name.back()), e.argumentCount());
          if (postgresCalendarCall(q, e) && !targetLanguage.postgresAtLeast(since))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              e.name.back() + " is unavailable on this PostgreSQL version"});
          continue;
        }
        const auto exact = transferableTemporal(e) ? postgresCalendarInteger(model, q, e) : std::nullopt;
        if (!exact) {
          issue(errors, e.origin, e.name.back() + " needs an exact temporal overload, time zone and result type mapping");
          continue;
        }
        // Every selected field is exactly representable in PostgreSQL float8
        // and T-SQL FLOAT (default precision 53). Preserve that type for 0 too.
        if (q.expressions.size() + appended.size() >= targetNodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "calendar rewrite exceeds expression node limit"});
          continue;
        }
        ModelExpression value;
        value.kind = ExprKind::Number;
        value.type = ValueType::Integer;
        value.origin = e.origin;
        value.value = std::to_string(*exact);
        ModelExpression cast;
        cast.kind = ExprKind::Cast;
        cast.type = ValueType::Decimal;
        cast.origin = e.origin;
        cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
        BasicTypeSpec<std::vector<std::string>> type;
        type.name = {"FLOAT"};
        type.origin = e.origin;
        change(Change::DateLiteral, e.origin, "DATE_PART(" + q.expressions.at(e.operands.front()).value + ", ...)",
               "CAST(" + value.value + " AS FLOAT)");
        cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
        appended.push_back(std::move(value));
        e = std::move(cast);
        continue;
      }
      if (nativeMySql && target == source && targetLanguage.extension == SqlExtension::None) {
        if (e.mysqlOrEmpty().jsonValue && !targetLanguage.mySqlAtLeast(8, 0, 21))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "JSON_VALUE requires MySQL 8.0.21 or later"});
        if (e.kind == ExprKind::Window && !e.operands.empty() && !targetLanguage.mySqlAtLeast(8, 0, 14)) {
          const auto &call = q.expressions.at(e.operands.front());
          if (call.kind == ExprKind::Call && !call.routineResolved && call.name.size() == 1 &&
              (call.nameQuoted.empty() || !call.nameQuoted.front()) &&
              mySqlJsonAggregate(model.sourceProfile(q), asciiUpper(call.name.front())))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "windowed JSON aggregates require MySQL 8.0.14 or later"});
        }
      }
      if ((nativeMySql || isExactReferenceEngine(model.sourceProfile(q), CoreReferenceEngine::MariaDb)) &&
          e.kind == ExprKind::Call && !e.routineResolved && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (mySqlJsonAggregate(model.sourceProfile(q), name)) {
          if (target != source || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, name + " requires native aggregation, ordering and JSON null semantics");
          else if (!mySqlJsonAggregateAvailable(target, targetLanguage))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              name + " is unavailable in the target database version"});
          continue;
        }
        if (const auto *fn = mySqlJsonFunction(model.sourceProfile(q), name)) {
          if (target != source || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, name + " requires a compatible JSON representation, path and error policy");
          else if (!fn->available(target, targetLanguage))
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              name + " is unavailable in the target database version"});
          continue;
        }
      }
      if (e.sqlServerOrEmpty().triggerTest) {
        if (!dialectSpecFor(source).isFamily(DialectFamily::SqlServer) || source != target || model.sourceExtension != targetLanguage.extension ||
            !options.qualifiers.empty())
          issue(errors, e.origin, "trigger column tests require the original SQL Server trigger subject");
        continue;
      }
      if ((nativeTsql || nativeMySql) && e.kind == ExprKind::Call && !e.routineResolved && e.name.size() == 1 &&
          (e.nameQuoted.empty() || !e.nameQuoted.front())) {
        const auto name = asciiUpper(e.name.front());
        if (nativeTsql) {
          if (const auto *json = sqlServerJsonScalar(name)) {
            if (target != source || targetLanguage.extension != SqlExtension::None) {
              issue(errors, e.origin, name + " needs a native JSON path, null and error policy");
            } else if (featureStatus(target, targetLanguage, json->feature) != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                name + " is unavailable in the target SQL Server version"});
            } else if (e.sqlServerOrEmpty().jsonClause && featureStatus(target, targetLanguage,
                           e.sqlServerOrEmpty().jsonClause->requiresJsonInput() ? SqlFeature::SqlServerJsonPathClauses
                                                                     : SqlFeature::SqlServerIsJsonConstraint)
                           != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.sqlServerOrEmpty().jsonClause->origin,
                                e.sqlServerOrEmpty().jsonClause->requiresJsonInput()
                                    ? "native JSON path clauses require SQL Server 2025 or later"
                                    : "ISJSON type constraints require SQL Server 2022 or later"});
            } else if (json->pathIndex && e.operands.size() > json->pathIndex &&
                       q.expressions.at(e.operands[json->pathIndex]).kind == ExprKind::Parameter &&
                       featureStatus(target, targetLanguage, SqlFeature::SqlServerJsonVariablePath) != FeatureStatus::Available) {
              errors.push_back({DiagnosticCode::UnsupportedVersion, q.expressions.at(e.operands[json->pathIndex]).origin,
                                "a variable JSON path requires SQL Server 2017 or later"});
            }
            continue;
          }
        }
        if (nativeTsql && (sqlServerConstructor(name) ||
                           ((name == "DATETRUNC" || name == "DATEADD") && dialectSpecFor(target).isFamily(DialectFamily::Postgres)))) {
          if (target == source && targetLanguage.extension == SqlExtension::None) {
            if (!targetLanguage.sqlServerAtLeast(11))
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                name + " requires SQL Server 2012 or later"});
            continue;
          }
          if (consumedConstructors.count(static_cast<ExprId>(&e - q.expressions.data()))) continue;
          const auto value = transferableTemporal(e) ? sqlServerConstructedValue(model, q, e, wideOffsets) : std::nullopt;
          if (!value || !value->mapsToPostgres()) {
            issue(errors, e.origin, name == "DATETIMEOFFSETFROMPARTS" ?
                  "DATETIMEOFFSETFROMPARTS requires a target that preserves the original time zone offset" :
                  name == "DATEADD" ? "DATEADD requires an exact offset, a known date and a lossless PostgreSQL projection. Offsets outside int require SQL Server 2025" :
                  name == "DATETRUNC" ? "DATETRUNC requires a session-independent unit, an exact constructor and a PostgreSQL projection with at most six fractional digits" :
                  name + " requires a direct PostgreSQL projection with exact components and at most six fractional digits");
            continue;
          }
          ModelExpression replacement;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.origin = e.origin;
          type.name = {value->result == "DATE" ? "DATE" : value->result == "TIME" ? "TIME" : "TIMESTAMP"};
          auto after = type.name.front();
          if (value->result != "DATE") {
            const auto scale = std::to_string(value->precision);
            type.arguments.push_back({TokenKind::Number, scale});
            after += "(" + scale + ")";
          }
          if (value->isNull) {
            if (q.expressions.size() + appended.size() >= targetNodeLimit) {
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "temporal rewrite exceeds expression node limit"});
              continue;
            }
            ModelExpression null;
            null.kind = ExprKind::Null;
            null.type = ValueType::Null;
            null.origin = e.origin;
            replacement.kind = ExprKind::Cast;
            replacement.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
            appended.push_back(std::move(null));
            after = "CAST(NULL AS " + after + ")";
          } else {
            replacement.kind = ExprKind::TypedLiteral;
            replacement.value = value->isoText();
            after += " '" + replacement.value + "'";
          }
          change(Change::DateLiteral, e.origin, name + "(...)", after);
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
        const auto *fn = nativeTsql ? sqlServerDateFunction(name) : nullptr;
        if (fn || (nativeMySql && mySqlDateFunction(name))) {
          if (target == source && targetLanguage.extension == SqlExtension::None) {
            if (nativeMySql) continue;
            if (!targetLanguage.sqlServerAtLeast(fn->since))
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                                e.name.front() + " is unavailable on this SQL Server version"});
            else if (fn->name == "DATEADD" && options.language.sqlServerAtLeast(17) &&
                     !targetLanguage.sqlServerAtLeast(17) && e.operands.size() == 3) {
              const auto &offset = q.expressions.at(e.operands[1]);
              const auto &domain = model.types.get(offset.sqlType);
              const bool narrow = domain.family == TypeFamily::Integer && domain.bits &&
                  (*domain.bits < 32 || (*domain.bits == 32 && domain.unsignedInteger == false));
              if (!narrow && offset.kind != ExprKind::Null && sqlServerOffsetFits(q, e, false) != true)
                errors.push_back({DiagnosticCode::UnsupportedVersion, offset.origin,
                                  "cannot prove DATEADD offset fits int before SQL Server 2025"});
            }
            continue;
          }
          if (nativeMySql && name == "TIMESTAMPADD") {
            const auto date = transferableTemporal(e) ? mySqlCalendarDate(model, q, e) : std::nullopt;
            if (!date) {
              issue(errors, e.origin, "TIMESTAMPADD requires a direct DATE projection, integral calendar offset and in-range result");
              continue;
            }
            auto result = q.expressions.at(e.operands.back());
            result.origin = e.origin;
            result.value = *date;
            change(Change::DateLiteral, e.origin, name + "(" + q.expressions.at(e.operands.front()).value + ", ...)",
                   "DATE '" + *date + "'");
            e = std::move(result);
            continue;
          }
          const auto fact = !transferableTemporal(e) ? std::nullopt :
              nativeMySql ? mySqlCalendarInteger(model, q, e) : sqlServerCalendarInteger(model, q, e);
          if (!fact) {
            issue(errors, e.origin, e.name.front() + " needs a proven calendar boundary, input type and session mapping");
            continue;
          }
          if (q.expressions.size() + appended.size() >= targetNodeLimit) {
            errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "calendar rewrite exceeds expression node limit"});
            continue;
          }
          // A generated signed decimal text cast preserves int vs bigint
          // even for negative differences and zero. No source text is parsed
          // according to the destination session's date settings.
          ModelExpression value;
          value.kind = ExprKind::String;
          value.origin = e.origin;
          value.type = ValueType::String;
          value.value = std::to_string(*fact);
          ModelExpression cast;
          cast.kind = ExprKind::Cast;
          cast.type = ValueType::Integer;
          cast.origin = e.origin;
          cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {nativeMySql || name == "DATEDIFF_BIG" ? "BIGINT" : "INTEGER"};
          type.origin = e.origin;
          const auto &part = q.expressions.at(e.operands.front());
          const auto before = part.kind == ExprKind::DatePart ? name + "(" + part.value + ", ...)" : name + "(...)";
          change(Change::DateLiteral, e.origin, before,
                 "CAST('" + value.value + "' AS " + type.name.front() + ")");
          cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          appended.push_back(std::move(value));
          e = std::move(cast);
          continue;
        }
      }
      if (dmSource && e.kind == ExprKind::Call && transferableTemporal(e)) {
        if (const auto date = damengTemporalValue(model, q, e)) {
          const auto resultFamily = model.types.get(e.sqlType).family;
          const bool time = resultFamily == TypeFamily::Time;
          const bool dateOnly = resultFamily == TypeFamily::Date;
          const auto &f = date->fields;
          const auto pad = [](int value, unsigned width = 2) {
            const auto s = std::to_string(value);
            return std::string(width - s.size(), '0') + s;
          };
          ModelExpression replacement;
          replacement.kind = ExprKind::TypedLiteral;
          replacement.origin = e.origin;
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {dateOnly ? "DATE" : time ? "TIME" : "TIMESTAMP"};
          type.origin = e.origin;
          if (!time) replacement.value = pad(f[0],4) + "-" + pad(f[1]) + "-" + pad(f[2]);
          if (!dateOnly) {
            type.arguments.push_back({TokenKind::Number, "6"});
            if (!time) replacement.value += " ";
            replacement.value += pad(f[3]) + ":" + pad(f[4]) + ":" + pad(f[5]) + "." + pad(f[6]/1000,6);
          }
          const auto &first = q.expressions.at(e.operands.front());
          const auto before = e.name.front() + (first.kind == ExprKind::DatePart ? "(" + first.value + ", ...)" : "(...)");
          change(Change::DateLiteral, e.origin, before,
                 type.name.front() + (dateOnly ? " '" : "(6) '") + replacement.value + "'");
          replacement.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          e = std::move(replacement);
          continue;
        }
        if (e.name.size() == 1 && e.name.front() == "TIMESTAMPDIFF") {
          const auto amount = damengCalendarInteger(model, q, e);
          if (!amount) {
            issue(errors, e.origin, "TIMESTAMPDIFF needs an exact signed integer duration");
            continue;
          }
          if (q.expressions.size() + appended.size() >= targetNodeLimit) {
            errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "DM8 duration rewrite exceeds expression node limit"});
            continue;
          }
          ModelExpression value;
          value.kind = ExprKind::String;
          value.origin = e.origin;
          value.value = std::to_string(*amount);
          value.type = ValueType::String;
          ModelExpression cast;
          cast.origin = e.origin;
          cast.kind = ExprKind::Cast;
          cast.type = ValueType::Integer;
          cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
          BasicTypeSpec<std::vector<std::string>> type;
          type.name = {"INTEGER"};
          type.origin = e.origin;
          cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
          change(Change::DateLiteral, e.origin, "TIMESTAMPDIFF(" + q.expressions.at(e.operands.front()).value + ", ...)",
                 "CAST('" + value.value + "' AS INTEGER)");
          appended.push_back(std::move(value));
          e = std::move(cast);
          continue;
        }
        if (e.name.size() == 1 && (e.name.front() == "DATEPART" || e.name.front() == "DATE_PART")) {
          if (const auto field = damengCalendarInteger(model, q, e)) {
            // All extracted fields in this subset are nonnegative int4.
            ModelExpression replacement;
            replacement.kind = ExprKind::Number;
            replacement.origin = e.origin;
            replacement.value = std::to_string(*field);
            replacement.type = ValueType::Integer;
            change(Change::DateLiteral, e.origin, e.name.front() + "(...)", replacement.value);
            e = std::move(replacement);
            continue;
          }
        }
        const auto dates = damengDayDifference(model, q, e);
        if (!dates) {
          issue(errors, e.origin, "DATEDIFF requires two unzoned DATE literals and day units");
          continue;
        }
        // A date minus a date yields int4 on PostgreSQL. This never
        // subtracts timestamps, changes units or invokes a session cast.
        const auto &lhs = q.expressions.at(dates->minuend).value;
        const auto &rhs = q.expressions.at(dates->subtrahend).value;
        const auto before = e.operands.size() == 2
            ? "DATEDIFF(DATE '" + lhs + "', DATE '" + rhs + "')"
            : "DATEDIFF(" + q.expressions.at(e.operands.front()).value + ", DATE '" + rhs + "', DATE '" + lhs + "')";
        change(Change::DateLiteral, e.origin, before, "DATE '" + lhs + "' - DATE '" + rhs + "'");
        ModelExpression difference;
        difference.origin = e.origin;
        difference.kind = ExprKind::Binary;
        difference.value = "-";
        difference.operands = {dates->minuend, dates->subtrahend};
        difference.type = e.type;
        difference.sqlType = e.sqlType;
        e = std::move(difference);
        continue;
      }
      if (e.kind == ExprKind::Call && e.name.size() == 1 &&
          extremumName(model.sourceProfile(q), asciiUpper(e.name.front())) &&
          extremumNulls(model.sourceProfile(q)) != ExtremumNulls::Unspecified &&
          (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || dialectSpecFor(target).isFamily(DialectFamily::Postgres)) &&
          targetLanguage.extension == SqlExtension::None) {
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && !targetLanguage.sqlServerAtLeast(16) &&
            !e.routineResolved && (e.nameQuoted.empty() || !e.nameQuoted.front()))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                            "GREATEST and LEAST require SQL Server 2022 or later"});
        else if (source != target)
          transferExtremum(model, q, e, {target, targetLanguage.extension}, postgresComparisonMayBeShadowed,
                           appended, targetNodeLimit, errors, change);
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && model.sourceExtension == SqlExtension::None &&
          e.kind == ExprKind::Call && e.name.size() == 1 && !e.routineResolved &&
          (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "CHOOSE") {
        if (convertLiteralNulls)
          lowerSqlServerChoice(model, q, e, appended, targetNodeLimit, errors, change);
        else if (target != source || targetLanguage.extension != SqlExtension::None)
          issue(errors, e.origin, "CHOOSE requires a target with compatible index and result type semantics");
        else if (!targetLanguage.sqlServerAtLeast(11))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "CHOOSE requires SQL Server 2012 or later"});
        continue;
      }
      if (source != target && oracleLnnvl(model.sourceProfile(q), e)) {
        if (!convertLiteralNulls || !oracleConditionPortable(model, q, e.operands.front())) {
          issue(errors, e.origin, "Oracle LNNVL requires PostgreSQL and an exact numeric comparison, IN list or null test");
          continue;
        }
        ModelExpression test;
        test.kind = ExprKind::TruthTest;
        test.origin = e.origin;
        test.type = ValueType::Boolean;
        test.sqlType = e.sqlType;
        test.value = "IS NOT TRUE";
        test.operands = e.operands;
        change(Change::ConditionalExpression, e.origin, "LNNVL", test.value);
        e = std::move(test);
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Oracle) && source != target && e.kind == ExprKind::Call &&
          e.name.size() == 1 && oracleNullFunctionName(model.sourceProfile(q), asciiUpper(e.name.front()))) {
        if (!transferableNull(e)) {
          issue(errors, e.origin, "Oracle and Dameng NULLIF/COALESCE require proven numeric types, compatible "
                                  "NULL handling and repeatable operands for PostgreSQL");
        } else if (!dmSource) {
          lowerNullFunction(q, e, true, appended, targetNodeLimit, errors, change);
        }
        continue;
      }
      if (decodeToCase(e)) {
        const auto proof = literalDecode(model.sourceProfile(), q, e);
        if (!proof || !proof->numericResult) {
          issue(errors, e.origin, dmSource ?
              "Dameng DECODE requires non-null integer searches and an exact integer result mapping" :
              "Oracle DECODE requires proven search coercions, first-result type and repeatable inputs");
        } else {
          lowerNullFunction(q, e, !dmSource, appended, targetNodeLimit, errors, change);
        }
        continue;
      }
      if (convertLiteralNulls && e.kind == ExprKind::Call &&
          (literalNullChoice(model.sourceProfile(), q, e) ||
           (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && sqlServerIntegerFallback(model, q, e)))) {
        lowerNullFunction(q, e, dialectSpecFor(source).isFamily(DialectFamily::Oracle) && !dmSource, appended, targetNodeLimit, errors, change);
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Call && !e.routineResolved &&
          e.name.size() == 1 && (e.nameQuoted.empty() || !e.nameQuoted.front()) && asciiUpper(e.name.front()) == "ISNULL") {
        issue(errors, e.origin, "ISNULL preserves the first argument's type and may truncate the replacement; "
                                "an explicit target type and length policy is required");
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Case &&
          e.name.size() == 1 && asciiUpper(e.name.front()) == "IIF") {
        change(Change::ConditionalExpression, e.origin, "IIF", "CASE WHEN ... THEN ... ELSE ... END");
        e.name.clear();
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && source != target &&
          ((e.kind == ExprKind::Number && firebirdHexInteger(e.value)) ||
           model.types.get(e.sqlType).flavor == "firebird-decfloat")) {
        issue(errors, e.origin, "Firebird hexadecimal sign and DECFLOAT precision require an explicit target mapping");
        continue;
      }
      if (firebirdPrecisionEpochChange &&
          ((e.kind == ExprKind::Binary && (e.value == "*" || e.value == "/")) ||
           (e.kind == ExprKind::Call && e.name.size() == 1 && asciiUpper(e.name.front()) == "SUM")) &&
          std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId operand) {
            const auto &type = model.types.get(q.expressions.at(operand).sqlType);
            return isFirebirdExactNumeric(type) && *type.bits >= 64;
          })) {
        issue(errors, e.origin, "Firebird 4 changed wide exact arithmetic and SUM result widths; this expression requires explicit version mapping");
        continue;
      }
      if (model.sourceExtension == SqlExtension::ClickHouse && targetLanguage.extension != SqlExtension::ClickHouse &&
          (e.clickHouseOrEmpty().tupleColumnParts || e.kind == ExprKind::ClickHouseTupleElement || e.kind == ExprKind::ClickHouseMap ||
           e.kind == ExprKind::ClickHouseMapFromArrays ||
           e.kind == ExprKind::ClickHouseArrayElementOrNull || e.kind == ExprKind::ClickHouseMapProjection ||
           e.kind == ExprKind::Subscript || e.kind == ExprKind::ArrayConstructor ||
           (e.kind == ExprKind::Row && e.value == "tuple"))) {
        issue(errors, e.origin, "ClickHouse tuple and collection access requires an explicit mapping");
        continue;
      }
      if (isDorisGrammar(model.sourceExtension) && e.kind == ExprKind::Convert && e.value == "TRY_CAST") {
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, e.origin, "转换 Doris TRY_CAST 需明确目标类型、转换失败及溢出的处理方式");
        else if (detail::dorisBefore4(targetLanguage))
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "目标 Doris 版本不支持 TRY_CAST"});
        continue;
      }
      if (isDorisGrammar(model.sourceExtension) &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        const auto op = e.kind == ExprKind::Call && !e.routineResolved
            ? builtinOperator(model.sourceProfile(), e.name, e.nameQuoted, e.argumentCount())
            : std::optional<OperatorInfo>{};
        if (e.castType && (e.castType->structured || e.castType->arrayDimensions)) {
          issue(errors, e.castType->origin, "转换 Doris 集合目标类型需明确字段位置、键和值的对应关系");
          continue;
        }
        if (e.kind == ExprKind::Cast && e.castType && e.castType->name.size() == 1 &&
            detail::dorisSignatureType(asciiUpper(e.castType->name.front()))) {
          // The MySQL wire dialect says nothing about Doris conversion
          // failures, byte lengths or the domain of a native integer cast.
          issue(errors, e.castType->origin, "跨方言转换 Doris CAST 需要明确类型范围和严格模式语义");
          continue;
        }
        if (e.kind == ExprKind::Subscript || e.kind == ExprKind::ArrayConstructor ||
            (op && isDorisGrammar(op->nativeProfile) && detail::dorisCollectionFunction(op->name))) {
          issue(errors, e.origin, "转换 Doris 集合表达式需明确映射构造方式、下标和缺失键处理");
          continue;
        }
      }
      if (e.kind == ExprKind::Subscript && source != target &&
          (dialectSpecFor(source).isFamily(DialectFamily::Firebird) || dialectSpecFor(target).isFamily(DialectFamily::Firebird)))
        issue(errors, e.origin, "Firebird subscripting requires the source array bounds and dimensionality");
      if (e.oracleOrEmpty().macroExpansion && (source != target || model.sourceExtension != targetLanguage.extension ||
                                     !options.qualifiers.empty()))
        issue(errors, e.origin, "Oracle SQL macro expansion requires the original dialect and schema resolution");
      else if (e.oracleOrEmpty().macroExpansion &&
               featureStatus(target, targetLanguage, oracleMacroFeature(*e.oracleOrEmpty().macroExpansion)) != FeatureStatus::Available)
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, "target Oracle version does not support this SQL macro invocation"});
      if (e.kind == ExprKind::SqlTrim &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        const auto asciiString = [&](ExprId id) {
          const auto &operand = q.expressions.at(id);
          return operand.kind == ExprKind::String && operand.mysqlOrEmpty().literalIntroducer.empty() &&
              std::all_of(operand.value.begin(), operand.value.end(),
                  [](unsigned char ch) { return ch >= 0x20 && ch < 0x7f; });
        };
        const auto &input = q.expressions.at(e.operands.front());
        const auto trimCharacter = e.operands.size() == 1 ? std::string(" ") :
            asciiString(e.operands.back()) ? q.expressions.at(e.operands.back()).value : std::string{};
        const auto isUnaliased = [&](const auto &projection) {
          return &q.expressions.at(projection.expression) == &e &&
              (projection.alias.empty() || projection.implicitAlias);
        };
        const bool targetTrim = featureStatus(target, targetLanguage, SqlFeature::StandardTrim) == FeatureStatus::Available;
        const bool targetDirection = !dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || e.value == "BOTH" ||
            featureStatus(target, targetLanguage, SqlFeature::SqlServerTrimDirection) == FeatureStatus::Available;
        if (!targetTrim || !targetDirection ||
            trimCharacter.size() != 1 || !asciiString(e.operands.front()) ||
            ((dialectConversionTraits(source).supportsMariaDbEmptyTrimBehavior ||
              dialectConversionTraits(target).supportsMariaDbEmptyTrimBehavior) &&
             input.value.find_first_not_of(trimCharacter.front()) == std::string::npos) ||
            std::any_of(q.projections.begin(), q.projections.end(), isUnaliased) ||
            std::any_of(q.returning.begin(), q.returning.end(), isUnaliased)) {
          issue(errors, e.origin, "TRIM conversion needs an aliased projection and a verified single-character text operation");
        } else {
          change(Change::TrimSyntax, e.origin, std::string(dialectProfileName(model.sourceProfile())) + " TRIM",
                 e.operands.size() == 1 && e.value == "BOTH" ? "TRIM(input)" :
                     "TRIM(" + e.value + " … FROM input)");
        }
        continue;
      }
      if (model.sourceExtension == SqlExtension::DuckDb && e.kind == ExprKind::Binary &&
          (e.value == "/" || e.value == "//") &&
          (targetLanguage.extension != SqlExtension::DuckDb ||
           (e.value == "/" && options.language.duckDbIntegerDivision != targetLanguage.duckDbIntegerDivision))) {
        issue(errors, e.origin, "DuckDB division requires matching target arithmetic and session semantics");
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && !e.localSymbol &&
          (e.kind == ExprKind::Parameter || e.kind == ExprKind::Variable) &&
          !e.value.empty() && e.value.front() == '@')
        issue(errors, e.origin, "SQL Server batch variables and system registers require a target binding or session mapping");
      if (needsStandardSqlServerNulls && sqlServerNullSensitive(q, e, source)) {
        const auto original = e.value;
        if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && q.context.sqlServerAnsiNulls == false &&
            lowerSqlServerNullEquality(model, q, e, target)) {
          change(Change::NullSafeComparison, e.origin, original + " (ANSI_NULLS OFF)", e.value);
        } else {
          issue(errors, e.origin, "this expression requires verified SQL Server ANSI_NULLS semantics for conversion");
          continue;
        }
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Postgres) && source != target && e.kind == ExprKind::Call &&
          e.name.size() == 1 && (asciiUpper(e.name.front()) == "NULLIF" || asciiUpper(e.name.front()) == "COALESCE")) {
        if (std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
              const auto &operand = q.expressions.at(id);
              return operand.extraOrEmpty().rowBinding || operand.kind == ExprKind::Row || operand.kind == ExprKind::Star;
            })) {
          issue(errors, e.origin, "conditional expressions on whole PostgreSQL rows require a composite type mapping");
          continue;
        }
        if (e.routineResolved || (!e.nameQuoted.empty() && e.nameQuoted.front())) {
          issue(errors, e.origin, "a PostgreSQL routine cannot be converted into a conditional keyword expression");
          continue;
        }
        if (asciiUpper(e.name.front()) == "NULLIF" && (postgresComparisonMayBeShadowed ||
            (isMySqlDialect(target) && !postgresNullIfToMySql(model, q, e)))) {
          issue(errors, e.origin, "NULLIF requires unshadowed equality, repeatable inputs and matching result types");
          continue;
        }
      }
      if (postgresComparisonMayBeShadowed &&
          (e.kind == ExprKind::Between || e.kind == ExprKind::In || e.kind == ExprKind::Quantified ||
           (e.kind == ExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=" ||
                e.value == "<" || e.value == "<=" || e.value == ">" || e.value == ">=" ||
                nullComparison(e.value) != NullComparison::None)))) {
        issue(errors, e.origin, "PostgreSQL comparison conversion needs pg_catalog ahead of custom operators");
        continue;
      }
      if (source != target && e.kind == ExprKind::Db2OrderOf) {
        issue(errors, e.origin, "Db2 ORDER OF inherits source sort keys that may not be projected");
        continue;
      }
      if (source != target && e.kind == ExprKind::Db2SpecialRegister) {
        issue(errors, e.origin, "Db2 " + e.value + " requires an explicit target session or clock mapping");
        continue;
      }
      if (source != target && e.extraOrEmpty().aggregateInputOrder) {
        issue(errors, e.origin, "aggregate ORDER BY requires equivalent target ordering and NULL semantics");
        continue;
      }
      if (source != target && e.kind == ExprKind::Collate) {
        issue(errors, e.origin, "COLLATE requires equivalent target collation and coercion rules");
        continue;
      }
      if (source != target && e.dialectOrEmpty().firebirdLiteralCharset) {
        issue(errors, e.dialectOrEmpty().firebirdLiteralCharset->origin,
              "Firebird character-set introducer requires a verified target encoding and string type");
        continue;
      }
      if (e.kind == ExprKind::AtTimeZone) {
        const bool local = e.value == "AT LOCAL";
        const auto feature = e.castType ? SqlFeature::MySqlUtcCast : local ? SqlFeature::AtLocalTimeZone : SqlFeature::AtTimeZone;
        if (source != target || model.sourceExtension != targetLanguage.extension) {
          issue(errors, e.origin, "time zone conversion requires an explicit target zone and result type mapping");
          continue;
        }
        if (local && dialectConversionTraits(source).supportsH2AtLocalVersionCheck && e.operands.size() == 1 &&
            !(options.language.nativeProductVersion == targetLanguage.nativeProductVersion)) {
          const auto &input = model.types.get(q.expressions.at(e.operands.front()).sqlType);
          const auto legacy = [](const std::optional<EngineVersion> &version) -> std::optional<bool> {
            if (!version) return {};
            if (!version->couldMeet(2, 2, 220)) return true;
            if (version->major > 2 || (version->minor && *version->minor > 2) || version->patch) return false;
            return {};
          };
          const auto from = legacy(options.language.nativeProductVersion);
          const auto to = legacy(targetLanguage.nativeProductVersion);
          // H2 2.2.220 changed AT LOCAL to convert already-zoned values to
          // the session zone. A target with the other behavior needs a mapping.
          if (input.timeZone != TimeZoneKind::Without && (!from || !to || from != to)) {
            issue(errors, e.origin, "H2 AT LOCAL on a zoned operand changes behavior across version 2.2.220");
            continue;
          }
        }
        if (featureStatus(target, targetLanguage, feature) == FeatureStatus::Available) continue;
        if (local && dialectSpecFor(source).isFamily(DialectFamily::Postgres) && usesCoreSqlGrammar(model.sourceExtension) &&
            e.operands.size() == 1) {
          const auto &input = model.types.get(q.expressions.at(e.operands.front()).sqlType);
          const auto &result = model.types.get(e.sqlType);
          const auto targetZone = input.timeZone == TimeZoneKind::With ? TimeZoneKind::Without : TimeZoneKind::With;
          if (input.family == TypeFamily::Timestamp && input.opaqueName.empty() && input.flavor.empty() &&
              !input.arrayDimensions && (input.timeZone == TimeZoneKind::With || input.timeZone == TimeZoneKind::Without) &&
              result.family == TypeFamily::Timestamp && result.timeZone == targetZone) {
            // PostgreSQL's timestamp AT LOCAL overloads call the same native
            // functions as the two casts, including DST and infinity handling.
            BasicTypeSpec<std::vector<std::string>> type;
            type.name = {"TIMESTAMP"};
            type.modifiers = {targetZone == TimeZoneKind::With ? "WITH TIME ZONE" : "WITHOUT TIME ZONE"};
            type.origin = e.origin;
            change(Change::Type, e.origin, "AT LOCAL", "CAST(value AS TIMESTAMP " + type.modifiers.front() + ")");
            e.kind = ExprKind::Cast;
            e.value.clear();
            e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
            continue;
          }
        }
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "target version does not support " + e.value + " for this operand type"});
        continue;
      }
      if (source!=target && e.kind==ExprKind::LikeEscape) {
        issue(errors,e.origin,"LIKE/ILIKE ESCAPE requires an explicit target escape and collation policy");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Binary &&
          (e.value=="GLOB" || e.value=="NOT GLOB")) {
        issue(errors,e.origin,"SQLite GLOB wildcard and case-sensitive matching requires an explicit target mapping");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Binary &&
          (e.value=="REGEXP" || e.value=="NOT REGEXP")) {
        issue(errors,e.origin,"regular-expression engines and collations require an explicit target mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::TruthTest) {
        const auto type = q.expressions.at(e.operands.front()).type;
        if ((!dialectConversionTraits(target).supportsH2TruthTestTarget) ||
            (!family && type != ValueType::Boolean && type != ValueType::Null))
          issue(errors, e.origin, "IS TRUE/FALSE/UNKNOWN requires a compatible Boolean operand and target truth semantics");
      }
      if (source != target && e.kind == ExprKind::Between &&
          (e.value == "BETWEEN SYMMETRIC" || e.value == "NOT BETWEEN SYMMETRIC")) {
        const auto &value = q.expressions.at(e.operands[0]);
        const auto low = exactSignedIntegerLiteral(q, e.operands[1], false);
        const auto high = exactSignedIntegerLiteral(q, e.operands[2], false);
        const bool simple = value.kind == ExprKind::Null ||
                            (value.kind == ExprKind::Name && value.binding && value.type == ValueType::Integer) ||
                            exactSignedIntegerLiteral(q, e.operands[0], false).has_value();
        if (low && high && simple) {
          const auto before=e.value+" "+std::to_string(*low)+" AND "+std::to_string(*high);
          if (*low > *high) std::swap(e.operands[1], e.operands[2]);
          e.value.resize(e.value.size() - std::string_view(" SYMMETRIC").size());
          change(Change::SymmetricBounds,e.origin,before,e.value+" "+
                 std::to_string(std::min(*low,*high))+" AND "+std::to_string(std::max(*low,*high)));
        } else {
          issue(errors, e.origin, "BETWEEN SYMMETRIC needs exact integer bounds to preserve comparison and evaluation");
        }
      }
      if ((dmSource || nativeOracle) && e.kind == ExprKind::Interval &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        if (!transferableTemporal(e) || !lowerQualifiedInterval(model.sourceProfile(q), e, change))
          issue(errors, e.origin, "interval conversion requires a direct PostgreSQL projection with at most "
                                  "six fractional digits, no rounding and a month count in range");
        continue;
      }
      if(source!=target && (e.kind==ExprKind::Interval || e.kind==ExprKind::Extract)) {
        issue(errors,e.origin,"interval / EXTRACT conversion requires an explicit calendar, field, precision and result-type mapping");continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && e.kind == ExprKind::Extract &&
          (e.value == "TIMEZONE_HOUR" || e.value == "TIMEZONE_MINUTE") &&
          featureStatus(target, targetLanguage, SqlFeature::AtTimeZone) != FeatureStatus::Available) {
        errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                          "Firebird EXTRACT of a time zone field requires Firebird 4 or later"});
        continue;
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && target == source && e.kind == ExprKind::TypedLiteral) {
        const auto &type = model.types.get(e.sqlType);
        const bool sourceLegacy =
            featureStatus(source, options.language, SqlFeature::FirebirdExtendedTypes) != FeatureStatus::Available;
        const bool targetLegacy =
            featureStatus(target, targetLanguage, SqlFeature::FirebirdExtendedTypes) != FeatureStatus::Available;
        if (sourceLegacy != targetLegacy &&
            (type.family == TypeFamily::Date || type.family == TypeFamily::Time || type.family == TypeFamily::Timestamp)) {
          const auto original = inspectFirebirdTemporalLiteral(type.family, e.value, sourceLegacy);
          const auto emitted = inspectFirebirdTemporalLiteral(type.family, e.value, targetLegacy);
          if (original.relative || (!original.zone.empty() && targetLegacy)) {
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin, original.relative
                ? "relative typed datetime literals require Firebird 3 or earlier"
                : "zoned temporal literals require Firebird 4 or later"});
          } else if (!emitted.error.empty() || original.zone != emitted.zone ||
                     !(original.components == emitted.components)) {
            issue(errors, e.origin, "Firebird temporal literal spelling changes meaning across Firebird 4");
          }
        }
        continue;
      }
      if (dmSource && e.kind == ExprKind::TypedLiteral && source != target) {
        if (consumedConstructors.count(static_cast<ExprId>(&e - q.expressions.data()))) continue;
        // The profile check above has already diagnosed any unsafe site.
        if (!transferableTemporal(e)) continue;
        const auto &domain = model.types.get(e.sqlType);
        if (domain.family == TypeFamily::Date) continue;
        auto syntax = *e.castType;
        const auto oldName = syntax.name.front();
        syntax.name.front() = domain.family == TypeFamily::Time ? "TIME" : "TIMESTAMP";
        const auto precision = std::to_string(*domain.precision);
        syntax.arguments.push_back({TokenKind::Number, precision});
        change(Change::DateLiteral, e.origin, oldName + " '" + e.value + "'",
               syntax.name.front() + "(" + precision + ") '" + e.value + "'");
        e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
        continue;
      }
      if(e.kind==ExprKind::TypedLiteral && source!=target) {
        const auto &t=e.castType;
        // Only an explicit Gregorian ISO DATE is portable without session
        // DateStyle/NLS/time-zone/precision or custom input-function policy.
        const bool date=t && t->name.size()==1 && asciiUpper(t->name[0])=="DATE" &&
          (t->nameQuoted.empty() || !t->nameQuoted[0]) && t->arguments.empty() &&
          t->modifiers.empty() && !t->arrayDimensions && gregorianDateFields(e.value);
        if(!date || !dialectConversionTraits(target).supportsDateLiteralTarget) {
          issue(errors,e.origin,"typed literal requires an explicit target input/type/time-zone policy; only Gregorian DATE literals (1000..9999) have a proven mapping");
        } else if(dialectSpecFor(target).isFamily(DialectFamily::SqlServer)) {
          if(q.expressions.size()+appended.size()>=options.language.limits.nodes) {
            issue(errors,e.origin,"target expression node limit exceeded");continue;
          }
          ModelExpression string;string.kind=ExprKind::String;string.type=ValueType::String;
          string.origin=e.origin;string.value=e.value.substr(0,4)+e.value.substr(5,2)+e.value.substr(8,2);
          change(Change::DateLiteral,e.origin,"DATE '"+e.value+"'","CAST('"+string.value+"' AS DATE)");
          const auto id=static_cast<ExprId>(q.expressions.size()+appended.size());
          appended.push_back(std::move(string));
          e.kind=ExprKind::Cast;e.value.clear();e.name={"DATE"};e.nameQuoted={false};e.operands={id};
        }
        continue;
      }
      if (e.kind == ExprKind::Name && !e.localSymbol) {
        if (e.name.size() > 2)
          mappedName(e.name, e.origin);
      }
      if (e.extra() && e.extra()->window)
        preserveNullOrdering(q, e.extraMut().window->ordering, e.origin);
      if (source!=target && e.extraOrEmpty().withinGroup) {
        issue(errors,e.origin,"ordered-set aggregate requires an explicit target mapping");
        continue;
      }
      if (source != target && e.hasDialectPayload()) {
        if (const auto *o = e.oracle(); o && o->listAgg) {
          issue(errors, e.origin, "Oracle LISTAGG requires equivalent overflow, byte limits, ordering and return type");
          continue;
        }
        if (const auto *m = e.mysql()) {
          if (m->fullText) {
            issue(errors, e.origin, "MATCH AGAINST requires a target mapping for tokenization, index coverage and relevance scores");
            continue;
          }
          if (m->groupConcat) {
            issue(errors, e.origin, "GROUP_CONCAT requires an explicit mapping for aggregate order, separator and length limits");
            continue;
          }
        }
      }
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source != target && e.kind == ExprKind::Variable) {
        issue(errors, e.origin, "SQL Server system variable requires an explicit target session mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::SqlServerTypeMethod) {
        issue(errors, e.origin, "SQL Server CLR type methods require an equivalent target type and method mapping");
        continue;
      }
      if (e.kind == ExprKind::OracleRemoteCall) {
        if (source != target || targetLanguage.extension != model.sourceExtension || !options.qualifiers.empty())
          issue(errors, e.origin, "remote functions require a database link and signature mapping");
        continue;
      }
      if (e.kind == ExprKind::OracleSequenceValue) {
        // The program is relabelled with the target profile after this pass.
        // Check session-sensitive reads while the source profile is intact.
        if (source != target || model.sourceExtension != targetLanguage.extension)
          issue(errors, e.origin, "sequence values require an explicit mapping of target session and allocation semantics");
        else if (!e.oracleOrEmpty().sequenceDatabaseLink)
          mappedName(e.name, e.origin);
        continue;
      }
      if (e.kind == ExprKind::SequenceValue) { if (dialectSpecFor(source).isFamily(DialectFamily::Firebird) && source == target) { mappedName(e.name, e.origin); continue; }
        if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer)) {
          if (source != target || targetLanguage.extension != SqlExtension::None)
            issue(errors, e.origin, "SQL Server sequence allocation requires an explicit target migration policy");
          else if (featureStatus(target, targetLanguage, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "NEXT VALUE FOR requires SQL Server 2012 or later"});
          else
            mappedName(e.name, e.origin);
          continue;
        }
        if (source != target) {
          issue(errors, e.origin, "MariaDB sequence operations require equivalent target session and evaluation order");
          continue;
        }
        if (featureStatus(target, targetLanguage, SqlFeature::MariaDbSequences) != FeatureStatus::Available) {
          errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                            "the target requires MariaDB 10.3 or later for sequence values"});
          continue;
        }
      }
      if (source == target && model.sourceExtension != targetLanguage.extension &&
          (model.sourceExtension == SqlExtension::CockroachDb || targetLanguage.extension == SqlExtension::CockroachDb) &&
          e.kind == ExprKind::BinaryLiteral) {
        issue(errors, e.origin, "CockroachDB 与 PostgreSQL 的二进制字面量具有不同的位宽和编码语义");
        continue;
      }
      if (source != target && e.kind == ExprKind::BinaryLiteral) {
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        const auto next = q.expressions.size() + appended.size();
        if (!portableUnnest.binaryLiterals.count(id)) {
          issue(errors, e.origin, "binary literal requires a verified target type and encoding");
        } else if (next + 2 > targetNodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "target expression node limit exceeded"});
        } else {
          ModelExpression digits, encoding;
          digits.kind = encoding.kind = ExprKind::String;
          digits.type = encoding.type = ValueType::String;
          digits.origin = encoding.origin = e.origin;
          digits.value = std::move(e.value);
          encoding.value = "hex";
          appended.push_back(std::move(digits));
          appended.push_back(std::move(encoding));
          e.kind = ExprKind::Call;
          e.value.clear();
          e.name = {"pg_catalog", "decode"};
          e.nameQuoted = {false, false};
          e.operands = {static_cast<ExprId>(next), static_cast<ExprId>(next + 1)};
          change(Change::Type, e.origin, "Trino VARBINARY literal", "pg_catalog.decode with hex encoding");
        }
        continue;
      }
      if ((e.kind == ExprKind::PostgresCompositeField || e.kind == ExprKind::PostgresCompositeWildcard) &&
          (source != target || model.sourceExtension != targetLanguage.extension)) {
        issue(errors, e.origin, "composite field selection requires equivalent target record semantics");
        continue;
      }
      if (source != target && e.kind == ExprKind::NamedArgument) {
        issue(errors, e.origin, "named argument requires a verified mapping to the target routine signature");
        continue;
      }
      if (e.extraOrEmpty().jsonConstructor) {
        if (source != target || model.sourceExtension != targetLanguage.extension) {
          issue(errors,e.origin,"JSON constructor requires an explicit target null policy, key syntax and result-type mapping");
          continue;
        }
        if (nativeTsql) {
          const auto feature = e.extraOrEmpty().jsonConstructor->aggregate ? SqlFeature::SqlServerJsonAggregate :
              e.extraOrEmpty().jsonConstructor->returningJson ? SqlFeature::SqlServerJsonReturning : SqlFeature::SqlServerJsonConstructor;
          if (featureStatus(target, targetLanguage, feature) != FeatureStatus::Available)
            errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                              "this JSON constructor syntax is unavailable in the target SQL Server version"});
        }
      }
      if (e.extra() && e.extra()->window)
        preserveExclusion(*e.extraMut().window, e.origin);
      if (e.extraOrEmpty().windowNullTreatment) {
        const auto status = featureStatus(target, targetLanguage, SqlFeature::WindowNullTreatment);
        const auto &treatment = *e.extraOrEmpty().windowNullTreatment;
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        const bool nativeTarget = source == target || transferredWindows.count(id);
        if (!nativeTarget || status != FeatureStatus::Available) {
          if (treatment.mode == WindowNullTreatment::Respect) {
            change(Change::WindowNullTreatment, treatment.origin, "RESPECT NULLS", "default window NULL treatment");
            e.extraMut().windowNullTreatment.reset();
          } else if (!postgresOracleWindow || !usesCoreSqlGrammar(model.sourceExtension)) {
            const auto code = source == target && status == FeatureStatus::RequiresNewerVersion ?
                              DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax;
            errors.push_back({code, treatment.origin, "target would need an exact rewrite to skip NULL window values"});
          }
        }
      }
      if (e.extraOrEmpty().windowValuePosition && (source != target ||
          featureStatus(target, targetLanguage, SqlFeature::WindowValuePosition) != FeatureStatus::Available)) {
        const auto &position = *e.extraOrEmpty().windowValuePosition;
        if (position.direction == WindowValuePosition::First) {
          change(Change::WindowValuePosition, position.origin, "FROM FIRST", "default NTH_VALUE direction");
          e.extraMut().windowValuePosition.reset();
        } else if (!postgresOracleWindow || !usesCoreSqlGrammar(model.sourceExtension)) {
          issue(errors, position.origin, "target needs an exact rewrite for NTH_VALUE from the end of the frame");
        }
      }
      if (e.kind == ExprKind::TypeAnnotation &&
          (!dialectSpecFor(target).isFamily(DialectFamily::Postgres) || targetLanguage.extension != SqlExtension::CockroachDb)) {
        issue(errors, e.origin, "目标方言无法保留 CockroachDB 类型标注的约束语义");
        continue;
      }
      if (source!=target && e.kind==ExprKind::Convert) {
        issue(errors, e.origin, dialectConversionTraits(source).supportsMySqlCharacterConvertNote
            ? "MySQL character conversion requires a target-specific character set mapping"
            : "SQL Server CONVERT/TRY conversion requires an explicit style, failure/null and target-type mapping");
        continue;
      }
      if(e.kind==ExprKind::Cast && source!=target) {
        const auto before=e.castType?typeSpelling(*e.castType):joinNames(e.name);
        const auto id = static_cast<ExprId>(&e - q.expressions.data());
        if (portableUnnest.arrayCasts.count(id)) {
          auto type = *e.castType;
          const auto *element = postgresScalarArrayElement(model.types.get(e.sqlType));
          if (std::string_view(element) == "BYTEA") type.name = {"pg_catalog", "bytea"};
          else type.name = {element};
          type.nameQuoted.assign(type.name.size(), false);
          e.name = type.name;
          e.nameQuoted = type.nameQuoted;
          e.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
        } else {
          convertCast(model,q,e,source,target,errors);
        }
        change(Change::Type,e.origin,before,e.castType?typeSpelling(*e.castType):joinNames(e.name));
        continue;
      }
      if (e.kind == ExprKind::Binary && nullComparison(e.value) != NullComparison::None) {
        if (!family || legacySqlServer) {
          if (!predicateContext) predicateContext = predicateSites(q);
          const auto id = static_cast<std::size_t>(&e - q.expressions.data());
          if (model.sourceExtension != SqlExtension::None || !nativeNullSafePredicate(source) ||
              !nativeNullSafePredicate(target) || !predicateContext->at(id) || e.operands.size() != 2 ||
              !std::all_of(e.operands.begin(), e.operands.end(), [&](auto operand) {
                return exactNullSafeOperand(model, q, operand, target, legacySqlServer);
              })) {
            if (legacySqlServer)
              errors.push_back({DiagnosticCode::UnsupportedVersion, e.origin,
                  "SQL Server versions before 2022 require repeatable signed integer or NULL operands in a search condition"});
            else
              issue(errors, e.origin,
                    "NULL-safe conversion requires an exact signed integer or NULL on each side of a search condition");
            continue;
          }
          const auto before = e.value == "NULL_SAFE_EQUAL" ? "<=>" : e.value;
          const bool different = e.value == "IS DISTINCT FROM";
          if (legacySqlServer) {
            const auto limit = std::min(options.language.limits.nodes, targetLanguage.limits.nodes);
            if (!lowerLegacySqlServerComparison(q, e, appended, limit))
              errors.push_back({DiagnosticCode::ResourceLimit, e.origin, "target expression node limit exceeded"});
            else
              change(Change::NullSafeComparison, e.origin, before, "comparison with explicit NULL tests");
          } else if (mysqlFamily(target)) {
            e.value = "NULL_SAFE_EQUAL";
            if (different) {
              if (q.expressions.size() + appended.size() >= options.language.limits.nodes) {
                issue(errors, e.origin, "target expression node limit exceeded");
                continue;
              }
              const auto operand = static_cast<ExprId>(q.expressions.size() + appended.size());
              appended.push_back(e);
              e.kind = ExprKind::Unary;
              e.value = "NOT";
              e.operands = {operand};
            }
            change(Change::NullSafeComparison, e.origin, before, different ? "NOT (<=>)" : "<=>");
          } else {
            e.value = different ? "IS DISTINCT FROM" : "IS NOT DISTINCT FROM";
            const auto after = dialectSpecFor(target).isFamily(DialectFamily::Sqlite) ? (different ? "IS NOT" : "IS") : e.value;
            change(Change::NullSafeComparison, e.origin, before, after);
          }
          continue;
        }
      }
      if (e.kind == ExprKind::Call && model.sourceExtension != SqlExtension::None &&
          (model.sourceExtension != targetLanguage.extension ||
           !(options.language.nativeProductVersion == targetLanguage.nativeProductVersion)) &&
          (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
        const auto builtin = builtinOperator(model.sourceProfile(), e.name, e.nameQuoted, e.argumentCount());
        if (builtin && builtin->nativeProfile != SqlExtension::None && model.sourceExtension != targetLanguage.extension) {
          issue(errors, e.origin, builtin->name + " requires an explicit mapping for the target product");
          continue;
        }
        if (builtin && builtin->nativeTableResult) {
          const auto *before = builtin->nativeTableResult(options.language);
          const auto *after = builtin->nativeTableResult(targetLanguage);
          if (before->arityKnown && after->arityKnown && before->columns.size() != after->columns.size()) {
            issue(errors, e.origin, builtin->name + " returns different columns in the selected product releases");
            continue;
          }
        }
      }
      if (family) {
        if (source != target && e.kind == ExprKind::Call && !e.routineResolved) {
          const auto builtin = builtinOperator(source, e.name, e.nameQuoted, e.operands.size());
          if (builtin && !builtinOperator(target, e.name, e.nameQuoted, e.operands.size()))
            issue(errors, e.origin, builtin->name + " has no target builtin in this dialect");
        }
        continue;
      }
      auto numeric = [](ValueType t) {
        return t == ValueType::Integer || t == ValueType::Decimal;
      };
      auto temporal=[&](ExprId id) {
        const auto family=model.types.get(q.expressions.at(id).sqlType).family;
        return family==TypeFamily::Date || family==TypeFamily::Time || family==TypeFamily::Timestamp || family==TypeFamily::Interval;
      };
      if(e.kind==ExprKind::Binary && (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%"))
        for(auto id:e.operands)if(temporal(id)) {
          issue(errors,e.origin,"temporal arithmetic requires an explicit interval/calendar and result-type mapping");break;
        }
      auto mixed = [&](const std::vector<ExprId> &ids) {
        ValueType previous = ValueType::Unknown;
        const bool anyTemporal=std::any_of(ids.begin(),ids.end(),temporal);
        if(anyTemporal)for(auto id:ids) {
          const auto &expression=q.expressions.at(id);
          if(expression.kind!=ExprKind::Null && !temporal(id))return true;
        }
        for (auto id : ids) {
          const auto type = q.expressions.at(id).type;
          if (type == ValueType::Unknown || type == ValueType::Null)
            continue;
          if (previous != ValueType::Unknown && type != previous &&
              !(numeric(type) && numeric(previous)))
            return true;
          previous = type;
        }
        return false;
      };
      if (e.kind == ExprKind::Binary && e.operands.size() == 2) {
        if (e.value == "+" || e.value == "-" || e.value == "*")
          for (auto id : e.operands) {
            const auto type = q.expressions.at(id).type;
            if (type != ValueType::Unknown && type != ValueType::Null &&
                !numeric(type)) {
              issue(errors, e.origin,
                    "arithmetic/string/boolean implicit conversions differ "
                    "between dialects; use an explicit typed rewrite");
              break;
            }
          }
        else if ((e.value == "=" || e.value == "<>" || e.value == "<" ||
                  e.value == ">" || e.value == "<=" || e.value == ">=") &&
                 mixed(e.operands))
          issue(errors, e.origin,
                "mixed-type comparison requires an explicit coercion/collation "
                "policy");
      }
      if (e.kind == ExprKind::Call && e.name.size() == 1 &&
          (asciiUpper(e.name[0]) == "COALESCE" ||
           asciiUpper(e.name[0]) == "NULLIF") &&
          mixed(e.operands))
        issue(errors, e.origin,
              "mixed-type function arguments require an explicit "
              "result/coercion policy");
      if (e.kind == ExprKind::Case) {
        std::vector<ExprId> values;
        for (std::size_t i = e.value == "simple" ? 2 : 1; i < e.operands.size();
             i += 2)
          values.push_back(e.operands[i]);
        if (!e.operands.empty())
          values.push_back(e.operands.back());
        if (dialectConversionTraits(source).supportsMySqlDecimalCaseScaleCheck && dialectSpecFor(target).isFamily(DialectFamily::Postgres) &&
            !mysqlResultScalePortable(model, q, values))
          issue(errors, e.origin, "CASE requires a typed result and matching decimal scales");
        else if (mixed(values))
          issue(errors, e.origin,
                "mixed-type CASE results require an explicit result/coercion "
                "policy");
      }
      if (e.kind == ExprKind::Variable ||
          (e.kind == ExprKind::Parameter && !e.localSymbol))
        issue(errors, e.origin,
              "session variables/bind parameters require an explicit target "
              "binding policy");
      if (e.extraOrEmpty().unresolvedBooleanName)
        issue(errors, e.origin, "SQLite TRUE/FALSE needs column metadata to distinguish a name from a literal");
      if (e.kind == ExprKind::Binary &&
          (e.value == "/" || e.value == "%" || e.value == "DIV" || e.value == "XOR" || e.value == "ILIKE" ||
           e.value == "NOT ILIKE" ||
           e.value == "CONCAT"))
        issue(errors, e.origin,
              "operator " + e.value +
                  " has precision/null/collation semantics requiring an "
                  "explicit rewrite");
      if ((source != target || model.sourceExtension != targetLanguage.extension) &&
          e.kind == ExprKind::Binary &&
          postgresDistanceOperator(model.sourceProfile(q), e.value) != PostgresDistance::None) {
        issue(errors, e.origin, "PostgreSQL " + e.value + " requires explicit distance operator and input type mapping");
        continue;
      }
      if (source != target && e.kind == ExprKind::Binary &&
          hasFeatureGrammar(model.sourceProfile(), SqlFeature::PostgresJsonOperators) &&
          (postgresJsonOperator(e.value) ||
           (e.value == "-" && e.operands.size() == 2 &&
            postgresNativeType(model.types.get(q.expressions.at(e.operands.front()).sqlType), "jsonb"))))
        issue(errors, e.origin, "PostgreSQL operator " + e.value +
            " needs an explicit target mapping for its operand types and result semantics");
      if (e.kind == ExprKind::String && e.value.empty() &&
          (dialectSpecFor(source).isFamily(DialectFamily::Oracle) || dialectSpecFor(target).isFamily(DialectFamily::Oracle)))
        issue(errors, e.origin, dmSource || targetLanguage.extension == SqlExtension::Dameng
              ? "Dameng empty strings depend on COMPATIBLE_MODE; an explicit string/null policy is required"
              : "Oracle empty string is NULL; an explicit string/null policy is required");
      if (e.kind == ExprKind::Call) {
        auto n = e.name.empty() ? "" : asciiUpper(e.name.back());
        if (source != target) {
          if (const auto count = lowerWideCount(model, q, e)) {
            const auto id = static_cast<ExprId>(&e - q.expressions.data());
            if (renderWideCount(*count, {target, targetLanguage.extension}, q, e, appended,
                                options.language.limits.nodes, windowBases.count(id) != 0)) {
              change(Change::WideCount, e.origin, "COUNT_BIG", e.kind == ExprKind::Call ? "COUNT" : "64-bit count");
            } else {
              issue(errors, e.origin, "COUNT_BIG requires an equivalent 64-bit aggregate and NULL/equality semantics");
            }
            continue;
          }
        }
        if (transferredWindowCalls.count(static_cast<ExprId>(&e - q.expressions.data()))) {
          if (e.name.size() > 1)
            change(Change::Qualifier, e.origin, joinNames(e.name), n);
          e.name = {n};
          e.nameQuoted = {false};
          e.routineResolved = false;
          e.extraMut().routineSchema.clear();
          continue;
        }
        if ((dialectSpecFor(source).isFamily(DialectFamily::Db2) || dialectSpecFor(target).isFamily(DialectFamily::Db2)) &&
            (n == "COUNT" || n == "COUNT_BIG" || n == "SUM" || n == "AVG"))
          issue(errors, e.origin, "Db2 aggregates require an explicit result width, precision and overflow mapping");
        if((n=="SUM" || n=="AVG") && !e.routineResolved && e.operands.size()==1) {
          const auto &input=model.types.get(q.expressions.at(e.operands[0]).sqlType);
          const auto from=resolveAggregateType(source,n,input),to=resolveAggregateType(target,n,input);
          const auto known=[](const SqlType &type){return (type.family==TypeFamily::Integer && type.bits) || (type.family==TypeFamily::Floating && type.bits) || type.family==TypeFamily::Decimal;};
          if(!to.error.empty() || (known(from.type) && known(to.type) &&
             (from.type.family!=to.type.family || from.type.bits!=to.type.bits || from.type.unsignedInteger!=to.type.unsignedInteger ||
              from.type.precision!=to.type.precision || from.type.scale!=to.type.scale ||
              (from.type.family==TypeFamily::Decimal && (!from.type.precision || !from.type.scale || !to.type.precision || !to.type.scale)))))
            issue(errors,e.origin,"aggregate result domains / overflow or fractional behavior differ in this target; an explicit typed aggregate mapping is required");
        }
        if ((n == "CHAR_LENGTH" || n == "CHARACTER_LENGTH") &&
            (dialectSpecFor(target).isFamily(DialectFamily::Oracle) || dialectSpecFor(target).isFamily(DialectFamily::SqlServer)))
          issue(errors, e.origin,
                "character length functions differ for empty strings/trailing "
                "spaces in this target");
        if(e.routineResolved && portableCalls.count(n) && e.extraOrEmpty().routineSchema!="pg_catalog")
          issue(errors,e.origin,"resolved source routine cannot be assumed equivalent to a target builtin with the same name");
        if (e.name.size() != 1 || !portableCalls.count(n))
          issue(errors, e.origin,
                "function " + n +
                    " has no proven cross-dialect mapping (evaluation, types "
                    "or volatility may differ)");
        else {
          e.name = {n};
          e.nameQuoted = {false};
        }
      }
      if (e.kind==ExprKind::AggregateFilter &&
          !dialectSpecFor(target).isFamily(DialectFamily::Postgres) && !dialectSpecFor(target).isFamily(DialectFamily::Sqlite)) {
        const auto id=static_cast<ExprId>(&e-q.expressions.data());
        if(!countFilterTarget || e.operands.size()!=2 ||
           !portableCountPredicate(model,q,e.operands[1]) ||
           windowBases.count(id)) {
          issue(errors,e.origin,"aggregate FILTER needs a verified target rewrite for this expression and dialect");
          continue;
        }
        auto call=q.expressions.at(e.operands.front());
        const auto native=builtinOperator(source,call.name,call.nameQuoted,call.operands.size());
        const bool resolved=!call.routineResolved || (call.extraOrEmpty().routineSchema=="pg_catalog" &&
            call.routineKind==RoutineKind::Aggregate && call.routineVolatility==FunctionVolatility::Immutable);
        if(call.kind!=ExprKind::Call || !native || native->name!="COUNT" || !resolved ||
           call.distinct || call.operands.size()!=1) {
          issue(errors,e.origin,"only native COUNT without DISTINCT has an implemented FILTER-to-CASE rewrite");
          continue;
        }
        auto argument=call.operands.front();
        const auto &original=q.expressions.at(argument);
        const bool star=original.kind==ExprKind::Star && original.name.empty();
        if(!star && !portableCountOperand(q,model.types.get(original.sqlType),original) &&
           !exactSignedIntegerLiteral(q,argument,false)) {
          issue(errors,e.origin,"COUNT FILTER needs a portable scalar argument");
          continue;
        }
        if(q.expressions.size()+appended.size()+3>options.language.limits.nodes) {
          issue(errors,e.origin,"target expression node limit exceeded");
          continue;
        }
        const auto put=[&](ModelExpression value) {
          const auto next=static_cast<ExprId>(q.expressions.size()+appended.size());
          appended.push_back(std::move(value));
          return next;
        };
        if(star) {
          ModelExpression one;
          one.kind=ExprKind::Number;one.type=ValueType::Integer;one.value="1";one.origin=original.origin;
          argument=put(std::move(one));
        }
        ModelExpression null;
        null.kind=ExprKind::Null;null.type=ValueType::Null;null.origin=e.origin;
        ModelExpression conditional;
        conditional.kind=ExprKind::Case;conditional.value="searched";conditional.origin=e.origin;
        conditional.operands={e.operands[1],argument,put(std::move(null))};
        call.origin=e.origin;
        call.name={dialectSpecFor(target).isFamily(DialectFamily::SqlServer)?"COUNT_BIG":"COUNT"};
        call.nameQuoted={false};
        call.operands={put(std::move(conditional))};
        change(Change::AggregateFilter,e.origin,"COUNT(…) FILTER (WHERE …)",
               call.name.front()+"(CASE WHEN … THEN … ELSE NULL END)");
        e=std::move(call);
      }
      if (e.kind == ExprKind::Boolean && !dialectConversionTraits(target).supportsH2BooleanTarget)
        issue(errors, e.origin,
              "target SQL boolean representation needs context-aware mapping");
    }
    q.expressions.insert(q.expressions.end(),std::make_move_iterator(appended.begin()),std::make_move_iterator(appended.end()));
    bool expandedGroupByAll = false;
    if (oracleSource && q.groupByAll && !nativeOracleGroupingAll) {
      if (!q.oracleGroupingKeysResolved) {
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
  if (options.targetLanguage && isMySqlDialect(target)) {
    model.mysqlNoBackslashEscapes = options.targetLanguage->mysqlNoBackslashEscapes;
    model.mysqlPipesAsConcat = options.targetLanguage->mysqlPipesAsConcat;
  }
  return true;
}
bool lowerTarget(ModelProgram &model, Dialect target, const ConversionOptions &options,
                 std::vector<Diagnostic> &errors) {
  return lowerTarget(model,target,options,errors,{});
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
ConversionResult convertSql(Dialect source, Dialect target, std::string text,
                            ConversionOptions options) {
  ConversionResult result;
  std::vector<FidelityEntry> fidelityEntries;
  result.source = source;
  result.target = target;
  const bool bestEffort = options.mode == ConversionMode::BestEffortAnnotated;
    const auto makeFallbackComment = [&](std::string_view rawText, const std::vector<Diagnostic> &diags) {
      std::string sanitized(rawText);
      while (!sanitized.empty() && (sanitized.back() == ' ' || sanitized.back() == '\t' || sanitized.back() == '\r' || sanitized.back() == '\n' || sanitized.back() == ';')) sanitized.pop_back();
      for (std::size_t pos = 0; (pos = sanitized.find("*/", pos)) != std::string::npos;) { sanitized.replace(pos, 2, "* /"); pos += 3; }
      std::string header = "-- [Quesail Migration: Manual review required]";
      if (!diags.empty() && !diags.front().message.empty()) { header += " "; header += diags.front().message; }
      return header + "\n/* ORIGINAL SQL (" + dialectName(source) + " -> " + dialectName(target) + "):\n" + sanitized + "\n*/";
    };
  const auto finishResult = [&]() -> ConversionResult { detail::finalizeConversionFidelity(result, std::move(fidelityEntries)); return result; };
  const auto finishBestEffortTopLevelError = [&]() -> ConversionResult {
    result.sql = makeFallbackComment(text, result.diagnostics);
    result.manualStatements = 1;
    result.statementOutcomes.push_back({1, {0, text.size()}, ConversionDisposition::ManualRequired,
                                      result.sql, result.diagnostics});
    result.targetValidated = false;
    detail::finalizeConversionFidelity(result, std::move(fidelityEntries));
    return result;
  };
  auto targetLanguage = conversionTargetLanguage(options);
  if (auto mapped = detail::tryConvertDorisCrossDialect(source, target, text, options, targetLanguage)) return *mapped;
  const DialectProfile targetProfile{target, targetLanguage.extension};
  const bool damengSource = options.language.extension == SqlExtension::Dameng;
  const bool damengTarget = targetProfile.extension == SqlExtension::Dameng;
  const bool damengReadOnlyQuery = damengTarget && !damengSource && options.allowDamengReadOnlyQuery;
  const bool portableConversion = options.mode == ConversionMode::Portable;
  if (damengTarget && !damengSource && !damengReadOnlyQuery && !portableConversion) {
    issue(result.diagnostics, {}, "target Dameng conversion requires verified source type and session mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  const bool openGaussSource = options.language.extension == SqlExtension::OpenGauss;
  const bool openGaussTarget = targetProfile.extension == SqlExtension::OpenGauss;
  if ((openGaussSource || openGaussTarget) &&
      (openGaussSource != openGaussTarget || options.language.openGaussMode != targetLanguage.openGaussMode)) {
    issue(result.diagnostics, {}, "openGauss conversion across database products or compatibility modes requires explicit semantic mappings");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (!usesCoreSqlGrammar(targetProfile.extension) &&
      !openGaussTarget && !damengTarget &&
      !(targetProfile.extension == SqlExtension::PrestoSql && dialectConversionTraits(source).supportsTrinoCrossEngineCheck) &&
      !(targetProfile.extension == SqlExtension::CockroachDb && options.language.extension == targetProfile.extension) &&
      !(hasFeatureGrammar(targetProfile, SqlFeature::YugabyteExplain) &&
        options.language.extension == targetProfile.extension) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::OceanBaseTableGroup) &&
      !hasFeatureGrammar(targetProfile, SqlFeature::DuckDbMacros)) {
    issue(result.diagnostics, {}, "the conversion target has no SQL emitter for this dialect extension");
    return bestEffort ? finishBestEffortTopLevelError() : finishResult();
  }
  if (options.targetLanguage && options.language.shouldStop) {
    const auto stopSource = options.language.shouldStop;
    const auto stopTarget = targetLanguage.shouldStop;
    targetLanguage.shouldStop = [stopSource, stopTarget] {
      return stopSource() || (stopTarget && stopTarget());
    };
  }
  try {
    std::vector<std::size_t> separators;
    auto normalized = normalizeConversionScript(source, text, options.language,
                                                result.diagnostics, &separators);
    if (!result.diagnostics.empty())
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    Compilation tokens(source, normalized, options.language, "<conversion>");
    lex(tokens, true, true);
    if (!tokens.diagnostics.empty()) {
      result.diagnostics = tokens.diagnostics;
      return bestEffort ? finishBestEffortTopLevelError() : finishResult();
    }
    std::vector<Token> stream;
    for (const auto &t : tokens.tokens) {
      if (t.kind != TokenKind::Comment)
        stream.push_back(t);
      else if (polarDbHintAt(tokens, t.range.begin)) {
        // Statement splitting would discard a leading hint before lowering.
        issue(result.diagnostics, t.range, "conversion cannot preserve PolarDB optimizer hints");
        return bestEffort ? finishBestEffortTopLevelError() : finishResult();
      }
    }
    ConversionCatalog catalog(options.catalog);
    ScriptContext context(source, &catalog, options.names);
    ScriptLexicalHazards lexicalHazards;
    std::size_t cursor = 0, count = 0;
    BoundedOutputBuffer reportBuffer(options.maxModelBytes, options.language.shouldStop);
    std::ostream report(&reportBuffer);
    report.exceptions(std::ios::badbit | std::ios::failbit);
    const auto reportModel = [&](const auto &write) {
      if (!options.maxModelBytes || result.modelReportTruncated) return;
      try {
        write();
      } catch (const std::length_error &) {
        result.modelReportTruncated = true;
        reportBuffer.value.clear();
      }
    };
    reportModel([&] {
      report << "{\"source\":\"" << dialectName(source) << "\",\"target\":\""
             << dialectName(target) << "\",\"statements\":[";
    });
    bool comma = false;
    const auto reportStatement = [&](std::size_t begin, std::size_t end, const auto &dump) {
      reportModel([&] {
        if (comma) report << ',';
        report << "{\"sourceRange\":{\"begin\":" << begin << ",\"end\":" << end
               << "},\"model\":" << dump(reportBuffer.remaining()) << "}";
        comma = true;
      });
    };
    std::string generated;
    bool sqlServerBatchClosed=false,insertedSqlServerBatch=false;
    auto batch = separators.begin();
    std::size_t scannedBatch = 0;
    const std::size_t diagLimit = std::max<std::size_t>(1, options.language.limits.diagnostics);
    const auto recordOutcome = [&](std::size_t stmtNo, SourceRange origin, ConversionDisposition disp,
                                   std::string stmtSql, std::vector<Diagnostic> stmtDiags,
                                   bool sourceBatch, bool needsBatch, bool closesBatch) -> bool {
      if (disp == ConversionDisposition::Equivalent) ++result.equivalentStatements;
      else if (disp == ConversionDisposition::Degraded) ++result.degradedStatements;
      else ++result.manualStatements;
      result.statementOutcomes.push_back({stmtNo, origin, disp, stmtSql, stmtDiags});
      for (auto &d : stmtDiags) {
        if (result.diagnostics.size() < diagLimit)
          result.diagnostics.push_back(std::move(d));
      }
      const bool newTargetBatch = needsBatch || (sourceBatch && dialectSpecFor(target).isFamily(DialectFamily::SqlServer));
      const std::string separator = generated.empty() ? ""
          : (newTargetBatch && !sqlServerBatchClosed ? "\nGO\n\n" : "\n\n");
      if (separator == "\nGO\n\n") insertedSqlServerBatch = true;
      if (generated.size() > options.generation.maxBytes ||
          separator.size() > options.generation.maxBytes - generated.size() ||
          stmtSql.size() > options.generation.maxBytes - generated.size() - separator.size()) {
        issue(result.diagnostics, origin, "conversion output byte limit exceeded");
        return false;
      }
      generated += separator;
      generated += stmtSql;
      sqlServerBatchClosed = closesBatch;
      return true;
    };
    const auto emitManualFallback = [&](std::size_t stmtNo, std::size_t begin, std::size_t end,
                                        std::vector<Diagnostic> stmtDiags, bool sourceBatch) -> bool {
      if (end <= begin) {
        end = scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (end <= begin && cursor < stream.size()) end = std::max(stream[cursor].range.end, begin + 1);
      }
      std::string raw = end > begin && end <= normalized.size() ? normalized.substr(begin, end - begin) : std::string{};
      while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
      return recordOutcome(stmtNo, {begin, end}, ConversionDisposition::ManualRequired,
                           makeFallbackComment(raw, stmtDiags), std::move(stmtDiags), sourceBatch, false, false);
    };
    const auto tryPortableProc = [&](std::size_t begin, std::size_t &endPos, std::string &sqlOut, bool isRoutine) -> bool {
      if (options.mode == ConversionMode::Strict || (source == target && options.language.extension == targetProfile.extension)) return false;
      if (!isRoutine && !isProceduralDdlStart(stream, cursor)) return false;
      const auto nextBatch = batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch};
      if (endPos <= begin) endPos = findProceduralPortableEnd({source, options.language.extension}, normalized, stream, cursor, nextBatch);
      if (endPos <= begin || endPos > normalized.size()) return false;
      ConversionResult pRes;
      if (!tryConvertProceduralPortable({source, options.language.extension}, targetProfile, normalized.substr(begin, endPos - begin), options, pRes)) return false;
      sqlOut = std::move(pRes.sql);
      for (auto &fe : pRes.fidelity.entries) { fe.statement = count; fe.range = {begin, endPos}; fidelityEntries.push_back(std::move(fe)); }
      result.notes.insert(result.notes.end(), pRes.notes.begin(), pRes.notes.end());
      return true;
    };
    while (cursor < stream.size() && stream[cursor].kind != TokenKind::End) {
      if (statementSeparator(stream[cursor])) {
        ++cursor;
        continue;
      }
      if (++count > options.language.limits.statements) {
        issue(result.diagnostics, stream[cursor].range,
              "conversion statement limit exceeded");
        break;
      }
      auto begin = stream[cursor].range.begin;
      bool sourceBatch = false;
      if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer))
        while (batch != separators.end() && *batch < begin) {
          context.sqlServerBatchBoundary();
          sourceBatch = true;
          ++batch;
        }
      std::size_t end = begin;
      std::string sql;
      bool needsSqlServerBatch=false,closesSqlServerBatch=false;
      std::vector<Diagnostic> stmtDiags;
      auto &activeDiags = bestEffort ? stmtDiags : result.diagnostics;
      const auto checkLexicalMode = [&](bool routine) {
        if (const auto range = lexicalHazards.firstSensitiveToken(stream, cursor, end, normalized, routine)) {
          issue(activeDiags, *range, dialectSpecFor(source).isFamily(DialectFamily::Postgres) ?
              "earlier settings may change how PostgreSQL reads this string literal" :
              "earlier SQL_MODE changes may change how MySQL reads this token; use the matching session mode for this statement");
          return false;
        }
        return true;
      };
      const bool routineStart = isRoutineStart(source, stream, cursor, options.language);
      bool controlBatch = false;
      const auto useEnd = dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && begin >= scannedBatch
          ? sqlServerUsePrefixEnd(stream, cursor, options.language) : 0;
      if (!useEnd && dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && begin >= scannedBatch) {
        scannedBatch = batch == separators.end() ? normalized.size() : *batch;
        controlBatch = !routineStart && sqlServerControlSyntax(stream, cursor, scannedBatch, options.language);
      }
      bool stmtDegraded = false;
      if (routineStart || controlBatch) {
        if (damengReadOnlyQuery) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion accepts a SELECT body only");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool sameProduct = source == target && options.language.extension == targetProfile.extension;
        if (!usesCoreSqlGrammar(targetProfile.extension) &&
            !(damengTarget && portableConversion) &&
            (!sameProduct || !hasFeatureGrammar(targetProfile, SqlFeature::NativeRoutineEmission))) {
          issue(activeDiags, stream[cursor].range,
                "the target compatibility profile has no verified routine emitter");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto sourceNames = context.namesAtStatement(options.names);
        auto routine = compileRoutinePrefix(source, normalized.substr(begin,
          dialectSpecFor(source).isFamily(DialectFamily::SqlServer) ? scannedBatch - begin : std::string::npos),
                                            options.language, &context, sourceNames, controlBatch);
        if (!routine.ok()) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = routine.diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        end = controlBatch ? scannedBatch : (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) ? std::min(scannedBatch, begin + routine.ast.origin.end) : begin + routine.ast.scriptEnd());
        if (!checkLexicalMode(true)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (!controlBatch) if (auto error = context.observe(routine)) {
          activeDiags.push_back(*error); shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto emitted = emitRoutine(routine.model, target, options);
        if (!emitted.ok() || (options.mode != ConversionMode::Strict && emitted.sql.find("\"AUTONOMOUS_TRANSACTION\"") != std::string::npos)) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = emitted.diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        sql = emitted.sql;
        const bool sqlBody = routine.ast.postgresBody != PostgresRoutineBody::PlPgSql;
        const auto samePostgresTypes = sameProduct &&
            hasFeatureGrammar({source, options.language.extension}, SqlFeature::PostgresUserTypes);
        const bool sameSqlServerTableTypes = sameProduct && dialectSpecFor(source).isFamily(DialectFamily::SqlServer) &&
            std::any_of(routine.ast.symbols.begin(), routine.ast.symbols.end(),
                        [](const auto &symbol) { return symbol.sqlServerTableVariable; });
        const auto *targetCatalog = (sqlBody || routine.ast.oraclePackageBody || samePostgresTypes ||
            sameSqlServerTableTypes || (sameProduct && routine.ast.sqlServerTrigger)) &&
            source == target && options.qualifiers.empty() ? &context : nullptr;
        auto targetNames = options.names;
        if (sameProduct && dialectSpecFor(source).isFamily(DialectFamily::Postgres))
          targetNames.postgresRoutineNamePolicy = sourceNames.postgresRoutineNamePolicy;
        auto validated = controlBatch
            ? compileRoutinePrefix(target, sql, targetLanguage, targetCatalog, std::move(targetNames), true)
            : compileRoutine(target, sql, targetLanguage, targetCatalog, std::move(targetNames));
        if (!validated.ok()) {
          if (tryPortableProc(begin, end, sql, true)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = validated.diagnostics;
          for (auto &d : activeDiags) { d.range = {begin, end}; d.message = "target routine validation failed: " + d.message; }
          if (bestEffort) {
            stmtDegraded = true;
            sql = "-- [Quesail Migration: Degraded] " + (stmtDiags.empty() ? std::string("target routine validation note") : stmtDiags.front().message) + "\n" + sql;
          } else {
            break;
          }
        }
        if(source!=target && validated.ok()) {
          const ConversionChanges change{&result,count,begin,end};
          const auto &from=routine.ast, &to=validated.ast;
          change(ConversionChangeKind::RoutineBody, from.origin, dialectName(source),dialectName(target));
          change(ConversionChangeKind::Qualifier, from.origin,joinNames(from.name),joinNames(to.name));
          if(from.function && to.function) change(ConversionChangeKind::Type,from.result.origin,typeSpelling(from.result),typeSpelling(to.result));
          for(std::size_t i=0;i<std::min(from.parameters.size(),to.parameters.size());++i) {
            const auto &input=from.symbols.at(from.parameters[i]), &output=to.symbols.at(to.parameters[i]);
            change(ConversionChangeKind::Type,input.type.origin,typeSpelling(input.type),typeSpelling(output.type));
          }
          const bool hasOutParam = std::any_of(from.parameters.begin(), from.parameters.end(), [&](ProceduralSymbolId pid) {
            const auto m = from.symbols.at(pid).mode; return m == ParameterMode::Out || m == ParameterMode::InOut;
          });
          fidelityEntries.push_back({hasOutParam || !from.cursors.empty() ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
            count, "routine", std::string(dialectName(source)) + " routine", std::string(dialectName(target)) + " routine",
            "Translated procedural routine body, local variables, and control flow", {begin, end}});
          if (from.action == RoutineDefinitionAction::CreateOrReplace && (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) || isMySqlDialect(target)))
            fidelityEntries.push_back({FidelityLevel::Approximate, count, "routine", "CREATE OR REPLACE",
              dialectSpecFor(target).isFamily(DialectFamily::SqlServer) ? "CREATE OR ALTER" : "CREATE", "Adapted CREATE OR REPLACE routine clause to target dialect header", from.origin});
          if (from.damengEncryption || from.damengCalculate)
            fidelityEntries.push_back({FidelityLevel::ManualReviewRequired, count, "routine",
              from.damengEncryption ? "WITH ENCRYPTION" : "FOR CALCULATE", "(omitted)", "Dameng-specific routine attribute omitted during cross-dialect conversion", from.origin});
        }
        if (mysqlFamily(target)) {
          sql = mysqlClientDefinition(std::move(sql));
        } else if (dialectSpecFor(target).isFamily(DialectFamily::Firebird)) {
          sql = firebirdClientDefinition(std::move(sql));
        } else if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && !controlBatch) {
          sql += "\nGO";
          needsSqlServerBatch=true;
          closesSqlServerBatch=true;
        } else if (dialectSpecFor(target).isFamily(DialectFamily::Oracle))
          sql += "\n/";
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) {
            return dumpRoutineModel(routine, remaining, options.language.shouldStop);
          });
      } else {
        end = useEnd ? useEnd : scriptStatementEnd({source, options.language.extension}, stream, cursor, normalized.size(),
                                 batch == separators.end() ? std::nullopt : std::optional<std::size_t>{*batch});
        if (!checkLexicalMode(false)) {
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto sourceNames = context.namesAtStatement(options.names);
        sourceNames.sqlServerTablesComplete = false;
        auto targetNames = dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && source == target
            ? sourceNames : NameResolutionContext{};
        auto c = compile(source, normalized.substr(begin, end - begin),
                         options.language, &context, std::move(sourceNames));
        if (!c->ok()) {
          if (tryPortableProc(begin, end, sql, false)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          activeDiags = c->diagnostics; shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        if (damengReadOnlyQuery && (count != 1 || c->model.roots.size() != 1 ||
            std::any_of(c->model.queries.begin(), c->model.queries.end(), [](const auto &query) {
              return query.kind != StatementKind::Select || query.ddl || query.hierarchy ||
                     !query.rowLocks.empty() || query.sqlServerAssignsFromSelect() ||
                     query.selectInto || query.mysqlSelectInto || query.mysqlFileOutput ||
                     !query.oracleBulkSelectInto.empty();
            }))) {
          issue(activeDiags, {begin, end}, "Dameng migration query conversion needs one read-only SELECT");
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const auto statementNumber = count;
        if (dialectSpecFor(source).isFamily(DialectFamily::SqlServer) && c->statements.size() > 1) {
          count += c->statements.size() - 1;
          if (count > options.language.limits.statements) {
            issue(activeDiags, {begin, end}, "conversion statement limit exceeded");
            if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
            break;
          }
        }
        for (auto root : c->model.roots) {
          lexicalHazards.observe(c->model.queries.at(root - 1), options.language);
          if (auto error = context.observe(c->model, root))
            activeDiags.push_back(*error);
        }
        if (!activeDiags.empty()) {
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        auto program = c->model;
        const ConversionChanges change{&result,statementNumber,begin,end,&c->statements};
        const std::size_t prevFidelityCount = fidelityEntries.size();
        if (!lowerTarget(program, target, options, activeDiags, change, &fidelityEntries)) {
          fidelityEntries.resize(prevFidelityCount);
          if (tryPortableProc(begin, end, sql, false)) {
            while (cursor < stream.size() && stream[cursor].range.begin < end) ++cursor;
            if (!recordOutcome(count, {begin, end}, ConversionDisposition::Equivalent, std::move(sql), {}, sourceBatch, false, false)) break;
            continue;
          }
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        for (std::size_t fi = prevFidelityCount; fi < fidelityEntries.size(); ++fi) {
          fidelityEntries[fi].range.begin = std::min(begin + fidelityEntries[fi].range.begin, end);
          fidelityEntries[fi].range.end = std::min(begin + fidelityEntries[fi].range.end, end);
        }
        auto emitted = generateSql(program, targetProfile, options.generation);
        if (!emitted.ok()) {
          activeDiags = emitted.diagnostics;
          shift(activeDiags, begin);
          if (bestEffort && emitManualFallback(count, begin, end, std::move(stmtDiags), sourceBatch)) continue;
          break;
        }
        const bool verifyOracleMacros = dialectSpecFor(source).isFamily(DialectFamily::Oracle) && source == target &&
            options.language.extension == SqlExtension::None && targetLanguage.extension == SqlExtension::None &&
            options.qualifiers.empty() && std::any_of(program.queries.begin(), program.queries.end(), [](const auto &query) {
              return std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
                return expression.oracleOrEmpty().macroExpansion.has_value();
              });
            });
        if (verifyOracleMacros) targetNames = context.namesAtStatement(options.names);
        auto verified = compile(target, emitted.sql, targetLanguage, verifyOracleMacros ? &context : nullptr,
                                std::move(targetNames));
        if (!verified->ok()) {
          activeDiags = verified->diagnostics;
          for (auto &d : activeDiags) {
            d.range = {begin, end};
            d.message = "target grammar validation failed: " + d.message;
          }
          if (bestEffort) {
            stmtDegraded = true;
            std::string note = "-- [Quesail Migration: Degraded] " +
                (stmtDiags.empty() ? std::string("target grammar validation note") : stmtDiags.front().message) + "\n";
            sql = note + emitted.sql;
          } else {
            break;
          }
        } else {
          sql = emitted.sql;
        }
        if (dialectSpecFor(target).isFamily(DialectFamily::SqlServer) && program.roots.size()==1) {
          const auto &root=program.queries.at(program.roots.front()-1);
          needsSqlServerBatch=root.ddl && sqlServerDefinitionRequiresBatch(root.kind,root.ddl->object);
        }
        if(mysqlFamily(target) && program.roots.size()==1) {
          const auto &trigger=program.queries.at(program.roots.front()-1).trigger;
          if(trigger && trigger->compound)sql=mysqlClientDefinition(std::move(sql));
        }
        if(dialectConversionTraits(target).appendsSlashAfterPackageSpec && program.roots.size()==1) {
          const auto &package=program.queries.at(program.roots.front()-1).package;
          if(package && !package->drop)sql+="\n/";
        }
        if (!stmtDegraded)
          reportStatement(begin, end, [&](std::size_t remaining) { return dumpModel(*c, remaining); });
      }
      if (end <= begin) {
        issue(result.diagnostics, {begin, begin},
              "conversion made no progress");
        break;
      }
      while (cursor < stream.size() && stream[cursor].range.begin < end)
        ++cursor;
      if (needsSqlServerBatch && !closesSqlServerBatch) {
        auto next=cursor;
        while (next<stream.size() && statementSeparator(stream[next])) ++next;
        if (next<stream.size() && stream[next].kind!=TokenKind::End) {
          sql+="\nGO";
          closesSqlServerBatch=true;
          insertedSqlServerBatch=true;
        }
      }
      if (!recordOutcome(count, {begin, end},
                         stmtDegraded ? ConversionDisposition::Degraded : ConversionDisposition::Equivalent,
                         std::move(sql), std::move(stmtDiags), sourceBatch, needsSqlServerBatch, closesSqlServerBatch))
        break;
    }
    reportModel([&] { report << "]}"; });
    if (!count && result.diagnostics.empty())
      issue(result.diagnostics, {}, "no SQL statements to convert");
    if (result.diagnostics.empty() || (bestEffort && !generated.empty())) {
      std::stable_sort(result.changes.begin(), result.changes.end(),
        [](const auto& left,const auto& right){return left.origin.begin<right.origin.begin;});
      result.changes.erase(std::unique(result.changes.begin(),result.changes.end(),
          [](const auto& left,const auto& right){
            return left.statement==right.statement && left.kind==right.kind &&
                   left.origin.begin==right.origin.begin && left.origin.end==right.origin.end &&
                   left.before==right.before && left.after==right.after;
          }),result.changes.end());
      result.sql = std::move(generated);
      result.modelJson = std::move(reportBuffer.value);
      result.targetValidated = result.diagnostics.empty() && result.manualStatements == 0 && result.degradedStatements == 0;
      if (insertedSqlServerBatch)
        result.notes.push_back("SQL Server definition batches use GO client separators; execute with a batch-aware client.");
      if (options.allowDdlTransactionChange)
        result.notes.push_back(
            "DDL transaction behavior differences were explicitly allowed; "
            "review implicit commits before execution.");
      result.notes.push_back(
          "Object existence is not required for conversion. Source metadata "
          "is optional enrichment; unresolved shapes/types can still prevent "
          "rewrites that require proof. No objects have been created.");
      result.notes.push_back(
          "Target grammar validated offline. Server versions, catalog "
          "identities, collation, privileges and runtime data still require "
          "target-side review. SQL has not been executed.");
    }
  } catch (const CompilationAborted &) {
    result.diagnostics.push_back(
        {DiagnosticCode::Stopped,
         {},
         "conversion stopped by cancellation or resource limits"});
  } catch (const std::exception &e) {
    result.diagnostics.push_back(
        {DiagnosticCode::InvalidQueryShape, {}, e.what()});
  }
  if (!bestEffort && !result.diagnostics.empty()) {
    result.sql.clear();
    result.modelJson.clear();
    result.changes.clear();
    result.changesTruncated=false;
    result.modelReportTruncated = false;
    result.targetValidated = false;
  }
  return finishResult();
}
} // namespace quesail::sql::compiler
