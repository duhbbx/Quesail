#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::conversion_detail {

bool portableIntegerValues(const ModelStatement &query) {
  if (query.rows.empty() || query.rows.front().empty() || query.limit || query.offset ||
      !query.orderBy.empty() || !query.ctes.empty()) return false;
  std::vector<bool> typed(query.rows.front().size());
  for (const auto &row : query.rows) {
    if (row.size() != typed.size()) return false;
    for (std::size_t i = 0; i < row.size(); ++i) {
      const auto *cell = &query.expressions.at(row[i]);
      if (cell->kind == ExprKind::Null) continue;
      if (cell->kind == ExprKind::Unary && cell->operands.size() == 1 &&
          (cell->value == "+" || cell->value == "-"))
        cell = &query.expressions.at(cell->operands.front());
      if (cell->kind != ExprKind::Number || cell->value.empty() || cell->value.size() > 9 ||
          cell->value.find_first_not_of("0123456789") != std::string::npos) return false;
      typed[i] = true;
    }
  }
  return std::all_of(typed.begin(), typed.end(), [](bool known) { return known; });
}
bool seriesIntegerType(const SqlType &type) {
  return type.family == TypeFamily::Integer && (type.bits == 32 || type.bits == 64) &&
      type.unsignedInteger == false && !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty();
}
bool seriesIntegerArgument(const ModelStatement &query, ExprId id, Dialect source, int bits,
                                  std::optional<std::int64_t> &value) {
  const auto &expression = query.expressions.at(id);
  if (expression.kind == ExprKind::Cast && expression.value.empty() && expression.castType && expression.operands.size() == 1) {
    const auto resolved = resolveDeclaredType(*expression.castType, source, TypeUse::Cast);
    if (!resolved.error.empty() || !seriesIntegerType(resolved.type)) return false;
    bits = std::min(bits, *resolved.type.bits);
    id = expression.operands.front();
  }
  if (query.expressions.at(id).kind == ExprKind::Null) {
    value.reset();
    return true;
  }
  value = exactSignedIntegerLiteral(query, id, false);
  return value && (bits == 64 || (*value >= std::numeric_limits<std::int32_t>::min() &&
                                 *value <= std::numeric_limits<std::int32_t>::max()));
}
bool resolveIntegerSeries(ModelProgram &model, ModelStatement &query, ModelTable &table,
                                 const LanguageOptions &targetLanguage, std::set<QueryId> &functionBodies,
                                 std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  if (!table.definition || table.definition->columns.size() != 1 || table.sourceLateralKeyword ||
      table.ordinalityColumn || table.pivot || table.unpivot || table.sampling || !table.sqlServerHints.empty()) return false;
  const auto source = model.sourceDialect;
  const bool postgres = dialectSpecFor(source).isFamily(DialectFamily::Postgres);
  const ModelStatement *arguments = &query;
  const std::vector<ExprId> *operands = nullptr;
  const SqlType *type = nullptr;
  auto origin = table.sourceNameOrigin;
  if (postgres) {
    if (table.postgresFunction != PostgresRowFunction::GenerateSeries || !table.query) return false;
    arguments = &model.at(table.query - 1);
    if (arguments->projections.size() != 1) return false;
    const auto &call = arguments->expressions.at(arguments->projections.front().expression);
    if (call.kind != ExprKind::Call || (call.routineResolved && call.extraOrEmpty().routineSchema != "pg_catalog")) return false;
    if (call.name.size() == 1) {
      if (query.context.postgresSearchPathUnknown) return false;
      if (const auto &path = query.context.postgresSearchPath) {
        const auto catalog = std::find_if(path->begin(), path->end(), [](const auto &entry) {
          return entry.name == "pg_catalog";
        });
        if (catalog != path->begin() && catalog != path->end()) return false;
      }
    } else if (call.name.size() != 2 || call.name.front() != "pg_catalog") return false;
    origin = call.origin;
    operands = &call.operands;
    type = &model.types.get(call.sqlType);
  } else {
    if (!table.sqlServerFunction || table.sqlServerFunction->kind != SqlServerRowFunction::GenerateSeries) return false;
    operands = &table.sqlServerFunction->arguments;
    type = table.definition->columns.front().sqlType.get();
  }
  if (!type || !seriesIntegerType(*type) || operands->size() < 2 || operands->size() > 3) return false;
  ModelIntegerSeries series;
  series.bits = *type->bits;
  if (!seriesIntegerArgument(*arguments, operands->at(0), source, series.bits, series.start) ||
      !seriesIntegerArgument(*arguments, operands->at(1), source, series.bits, series.stop)) return false;
  if (operands->size() == 3) {
    if (!seriesIntegerArgument(*arguments, operands->at(2), source, series.bits, series.step) || series.step == 0)
      return false;
  } else {
    series.step = !postgres && series.start && series.stop && *series.start > *series.stop ? -1 : 1;
  }
  if (postgres && featureStatus(referenceEngineDialect(CoreReferenceEngine::SqlServer), targetLanguage, SqlFeature::SqlServerGenerateSeries) != FeatureStatus::Available) {
    errors.push_back({DiagnosticCode::UnsupportedVersion, origin,
                      "target GENERATE_SERIES requires SQL Server 2022 and database compatibility level 160"});
    return false;
  }
  if (table.alias.empty()) table.alias = table.name.back();
  table.integerSeries = std::move(series);
  if (postgres) functionBodies.insert(table.query);
  const auto before = postgres ? "PostgreSQL generate_series" : "SQL Server GENERATE_SERIES";
  auto after = std::string(postgres ? "GENERATE_SERIES" : "pg_catalog.generate_series") +
               (operands->size() == 2 ? " with explicit step " + std::to_string(*table.integerSeries->step)
                                     : " with the source step") +
               " and " + (table.integerSeries->bits == 64 ? "BIGINT" : "INTEGER") + " arguments";
  change(ConversionChangeKind::IntegerSeries, origin, before, std::move(after));
  return true;
}
bool portableCountOperand(const ModelStatement &query, const SqlType &type,
                                 const ModelExpression &value) {
  if (value.kind==ExprKind::Null) return true;
  if (value.kind!=ExprKind::Name || value.name.empty() || value.localSymbol ||
      value.outputColumn || !value.extraOrEmpty().coalescedBindings.empty() ||
      type.arrayDimensions || !type.opaqueName.empty())return false;
  // A bare range variable can denote the whole composite row in PostgreSQL.
  if(!value.binding && value.name.size()==1)
    for(const auto& table:query.tables)
      if(table.alias==value.name.front() || (table.alias.empty() && !table.name.empty() &&
         table.name.back()==value.name.front()))return false;
  return type.family==TypeFamily::Unknown || type.family==TypeFamily::Integer ||
         type.family==TypeFamily::String || type.family==TypeFamily::Decimal;
}
bool portableCountPredicate(const ModelProgram &program,const ModelStatement &query,ExprId root) {
  std::vector<ExprId> pending{root};
  for (std::size_t count=0;!pending.empty();++count) {
    if(count>=32 || pending.size()>32)return false;
    const auto &e=query.expressions.at(pending.back());
    pending.pop_back();
    if(e.type!=ValueType::Boolean)return false;
    if(e.kind==ExprKind::IsNull && e.operands.size()==1) {
      const auto &value=query.expressions.at(e.operands.front());
      if(!portableCountOperand(query,program.types.get(value.sqlType),value) &&
         !exactSignedIntegerLiteral(query,e.operands.front(),false))return false;
      continue;
    }
    if(e.kind==ExprKind::Unary && e.value=="NOT" && e.operands.size()==1) {
      pending.push_back(e.operands.front());
      continue;
    }
    if(e.kind!=ExprKind::Binary || e.operands.size()!=2)return false;
    if(e.value=="AND" || e.value=="OR") {
      pending.insert(pending.end(), e.operands.begin(),e.operands.end());
      continue;
    }
    if(e.value!="=" && e.value!="<>" && e.value!=">" && e.value!="<" &&
       e.value!=">=" && e.value!="<=")return false;
    for(const auto id:e.operands) {
      if(exactSignedIntegerLiteral(query,id,false))continue;
      const auto &value=query.expressions.at(id);
      const auto &type=program.types.get(value.sqlType);
      if(value.kind!=ExprKind::Name || !value.binding || !type.bits ||
         type.family!=TypeFamily::Integer || type.unsignedInteger!=false ||
         !portableCountOperand(query,type,value))return false;
    }
  }
  return true;
}
bool portableWindowNumber(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty()) return false;
  if (type.family == TypeFamily::Integer)
    return type.bits && *type.bits > 0 && *type.bits <= 64 && type.unsignedInteger == false;
  return (type.family == TypeFamily::Decimal || type.family == TypeFamily::Numeric) &&
         type.precision && *type.precision >= 1 && *type.precision <= 38 && type.scale &&
         *type.scale >= 0 && *type.scale <= *type.precision;
}

bool portableWindowDefault(const ModelStatement &q, ExprId value, const SqlType &domain) {
  if (q.expressions.at(value).kind == ExprKind::Null) return true;
  const auto integer = exactSignedIntegerLiteral(q, value, false);
  if (!integer) return false;
  if (domain.family == TypeFamily::Integer && domain.bits) {
    if (*domain.bits == 64) return true;
    const auto bound = std::int64_t{1} << (*domain.bits - 1);
    return *integer >= -bound && *integer < bound;
  }
  const auto digits = *domain.precision - *domain.scale;
  auto text = std::to_string(*integer);
  return *integer == 0 || std::size_t(digits) >= text.size() - std::size_t(text.front() == '-');
}

const char *windowTransferRefusal(const ModelProgram &program, const ModelStatement &q,
                                        const ModelExpression &window, Dialect target) {
  const auto &spec = *window.extraOrEmpty().window;
  const auto &call = q.expressions.at(window.operands.front());
  const auto builtin = builtinOperator(program.sourceDialect, call.name, call.nameQuoted, call.operands.size());
  const auto targetRoutine = builtin ? builtinOperator(target, {builtin->name}, {false}, call.operands.size())
                                    : std::nullopt;
  if (!builtin || !targetRoutine || call.kind != ExprKind::Call || call.distinct ||
      builtin->kind != RoutineKind::Window || targetRoutine->kind != RoutineKind::Window ||
      !windowSupportsNullTreatment(program.sourceDialect, builtin->name) ||
      !windowSupportsNullTreatment(target, targetRoutine->name) ||
      (call.routineResolved && (!dialectSpecFor(program.sourceDialect).isFamily(DialectFamily::Postgres) ||
        call.routineKind != RoutineKind::Window || call.extraOrEmpty().routineSchema != "pg_catalog")))
    return "the source routine must resolve to a navigation function available in both engines";
  if (call.operands.size() < builtin->minArguments || call.operands.size() > builtin->maxArguments)
    return "window routine argument count differs between engines";
  const auto &valueType = program.types.get(q.expressions.at(call.operands.front()).sqlType);
  if (!portableWindowNumber(valueType))
    return "the window value needs a known signed integer or bounded exact numeric type";
  const auto keysEnd = 1 + spec.partitions + spec.ordering.size();
  if (spec.ordering.empty() || keysEnd > window.operands.size())
    return "the converted navigation window requires an explicit ORDER BY";
  for (std::size_t i = 1; i < keysEnd; ++i)
    if (!portableWindowNumber(program.types.get(q.expressions.at(window.operands[i]).sqlType)))
      return "window partition and order keys need verified numeric comparison semantics";
  const bool offset = builtin->name == "LAG" || builtin->name == "LEAD";
  if (offset && (!spec.frameUnit.empty() || keysEnd != window.operands.size()))
    return "LAG and LEAD need the default frame for Oracle/PostgreSQL conversion";
  if (!offset && spec.frameUnit != "ROWS")
    return "the navigation window needs a ROWS frame to preserve peer and frame behavior";
  if (spec.exclusion != WindowExclusion::None && spec.exclusion != WindowExclusion::NoOthers)
    return "window frame exclusions need a separate target mapping";
  for (std::size_t i = keysEnd; i < window.operands.size(); ++i) {
    const auto bound = exactSignedIntegerLiteral(q, window.operands[i], false);
    if (!bound || *bound < 0 || *bound > 2147483647)
      return "window frame bounds need verified nonnegative integer literals";
  }
  if (call.operands.size() > 1) {
    const auto distance = exactSignedIntegerLiteral(q, call.operands[1], false);
    const auto minimum = offset && (!window.extraOrEmpty().windowNullTreatment ||
        window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Respect) ? 0 : 1;
    if (!distance || *distance < minimum || *distance > 2147483647)
      return "the offset or frame position must be an integer literal accepted by both engines";
  }
  if (call.operands.size() == 3 && !portableWindowDefault(q, call.operands[2], valueType))
    return "the LAG/LEAD default must be NULL or an integer literal within the value domain";
  return nullptr;
}

bool hasTotalWindowOrder(const ModelStatement &q, const ModelExpression &window) {
  if (q.kind != StatementKind::Select || q.tables.size() != 1 || !q.from ||
      !q.groupBy.empty() || !q.groupingSets.empty() || q.setOperation)
    return false;
  const auto &leaf = q.relations.at(q.from - 1);
  const auto &table = q.tables.front();
  if (leaf.left || leaf.right || leaf.table != 0 || table.pseudo || table.query ||
      !table.definition || table.definition->kind != ObjectKind::Table ||
      !table.definition->complete || !table.definition->primaryKeyKnown ||
      table.definition->primaryKey.empty())
    return false;
  const auto &definition = *table.definition;
  const auto &spec = *window.extraOrEmpty().window;
  std::set<std::string_view> orderedColumns;
  for (std::size_t i = 0; i < spec.ordering.size(); ++i) {
    const auto &key = q.expressions.at(window.operands.at(1 + spec.partitions + i));
    if (key.kind != ExprKind::Name || !key.binding || key.binding->scope != q.id ||
        key.binding->table != 0 || key.binding->column >= definition.columns.size())
      return false;
    orderedColumns.insert(definition.columns[key.binding->column].name);
  }
  return std::all_of(definition.primaryKey.begin(), definition.primaryKey.end(), [&](const auto &key) {
    return orderedColumns.count(key) != 0;
  });
}

WindowBound reversedWindowBound(WindowBound bound) {
  switch (bound) {
  case WindowBound::UnboundedPreceding: return WindowBound::UnboundedFollowing;
  case WindowBound::Preceding: return WindowBound::Following;
  case WindowBound::None: case WindowBound::CurrentRow: return WindowBound::CurrentRow;
  case WindowBound::Following: return WindowBound::Preceding;
  case WindowBound::UnboundedFollowing: return WindowBound::UnboundedPreceding;
  }
  return bound;
}

void reverseWindowFrame(ModelExpression &window) {
  auto &spec = *window.extraMut().window;
  for (auto &key : spec.ordering) {
    key.descending = !key.descending;
    key.explicitAscending = !key.descending;
    if (!key.nulls.empty()) key.nulls = key.nulls == "FIRST" ? "LAST" : "FIRST";
  }
  const auto start = reversedWindowBound(spec.between ? spec.end : WindowBound::CurrentRow);
  spec.end = reversedWindowBound(spec.start);
  spec.start = start;
  spec.between = true;
  // Offsets appear after the partition and order keys in start/end order.
  const auto offsetStart = window.operands.begin() + 1 + spec.partitions + spec.ordering.size();
  std::reverse(offsetStart, window.operands.end());
}

bool nativeNullSafePredicate(Dialect dialect) {
  return dialectConversionTraits(dialect).hasNativeNullSafePredicate;
}
std::vector<bool> predicateSites(const ModelStatement &q) {
  std::vector<bool> sites(q.expressions.size());
  std::vector<ExprId> work{q.where, q.having};
  for (const auto &relation : q.relations) work.push_back(relation.condition);
  for (const auto &e : q.expressions)
    if (e.kind == ExprKind::Case && e.value == "searched")
      for (std::size_t i = 0; i + 2 < e.operands.size(); i += 2) work.push_back(e.operands[i]);
  while (!work.empty()) {
    const auto id = work.back();
    work.pop_back();
    if (!id || sites.at(id)) continue;
    sites[id] = true;
    const auto &e = q.expressions.at(id);
    if ((e.kind == ExprKind::Binary && (e.value == "AND" || e.value == "OR")) ||
        (e.kind == ExprKind::Unary && e.value == "NOT"))
      work.insert(work.end(), e.operands.begin(), e.operands.end());
  }
  return sites;
}
bool exactNullSafeOperand(const ModelProgram &model, const ModelStatement &q,
                                 ExprId id, Dialect target, bool repeatable = false) {
  const auto &e = q.expressions.at(id);
  if (e.kind == ExprKind::Null || exactSignedIntegerLiteral(q, id, false)) return true;
  if (dialectConversionTraits(model.sourceDialect).supportsSqliteMaintenance || dialectConversionTraits(target).supportsSqliteMaintenance) return false;
  const auto &type = model.types.get(e.sqlType);
  if (type.family != TypeFamily::Integer || type.unsignedInteger != false ||
      !type.bits || *type.bits <= 0 || *type.bits > 64 || type.arrayDimensions ||
      type.sqliteAffinity || !type.opaqueName.empty())
    return false;
  if (e.kind == ExprKind::Name)
    return e.binding && !e.localSymbol && !e.outputColumn && e.extraOrEmpty().coalescedBindings.empty();
  return e.kind == ExprKind::Cast && exactIntegerCast(model, q, e, type, type) &&
         (!repeatable || exactNullSafeOperand(model, q, e.operands.front(), target, true));
}
// The two databases agree on spelling, but not on the result domain.
// MySQL can evaluate the first NULLIF operand twice and uses its original
// type. PostgreSQL may promote it to satisfy the selected equality operator.
bool mysqlNullIfPortable(const ModelProgram &model, const ModelStatement &q,
                                const ModelExpression &call) {
  if (call.operands.size() != 2) return false;
  const auto a = call.operands.front(), b = call.operands.back();
  if (q.expressions.at(a).kind == ExprKind::Null) return false;
  const auto firstDecimal = mySqlDecimalLiteral(q, a);
  if (!firstDecimal && !exactNullSafeOperand(model, q, a, referenceEngineDialect(CoreReferenceEngine::Postgres), true)) return false;
  return exactNullSafeOperand(model, q, b, referenceEngineDialect(CoreReferenceEngine::Postgres), true) ||
         (firstDecimal && mySqlDecimalLiteral(q, b));
}

// In the reverse direction MySQL can read the first expression twice.
// Do not expand a PostgreSQL expression with side effects or let the
// target silently select a different collation or numeric result type.
bool postgresNullIfToMySql(const ModelProgram &model, const ModelStatement &q,
                                  const ModelExpression &call) {
  if (call.operands.size() != 2) return false;
  const auto left = call.operands.front(), right = call.operands.back();
  if (q.expressions.at(left).kind == ExprKind::Null) return false;
  if (const auto a = mySqlDecimalLiteral(q, left)) {
    const auto b = mySqlDecimalLiteral(q, right);
    return q.expressions.at(right).kind == ExprKind::Null || (b && a->scale == b->scale);
  }
  return exactNullSafeOperand(model, q, left, referenceEngineDialect(CoreReferenceEngine::MySql), true) &&
         exactNullSafeOperand(model, q, right, referenceEngineDialect(CoreReferenceEngine::MySql), true);
}

bool mysqlResultScalePortable(const ModelProgram &model, const ModelStatement &q,
                                     const std::vector<ExprId> &results) {
  bool typed = false, decimal = false, unknownScale = false;
  std::optional<int> scale;
  for (const auto id : results) {
    const auto &arm = q.expressions.at(id);
    if (arm.kind == ExprKind::Null) continue;
    typed = true;
    const auto &type = model.types.get(arm.sqlType);
    decimal |= type.family == TypeFamily::Decimal;
    const auto current = type.family == TypeFamily::Integer ? std::optional<int>{0} : type.scale;
    if (!current) unknownScale = true;
    else if (scale && *scale != *current) unknownScale = true;
    else scale = current;
  }
  return typed && !(decimal && unknownScale);
}

template <typename ExactOperand>
bool exactNumericPredicate(const ModelExpression &test, const ExactOperand &exact) {
  if (test.kind == ExprKind::IsNull && test.operands.size() == 1)
    return exact(test.operands.front());
  if (test.kind != ExprKind::Binary || test.operands.size() != 2) return false;
  const auto &op = test.value;
  return (op == "=" || op == "<>" || op == "!=" || op == "<" || op == ">" ||
          op == "<=" || op == ">=" || nullComparison(op) != NullComparison::None) &&
         exact(test.operands[0]) && exact(test.operands[1]);
}

bool oracleExactNumericOperand(const ModelProgram &model, const ModelStatement &q, ExprId operand) {
  const auto &e = q.expressions.at(operand);
  if (e.kind == ExprKind::Name && e.binding && !e.localSymbol && !e.outputColumn &&
      e.extraOrEmpty().coalescedBindings.empty()) {
    // Bound NUMBER(p,s) is comparable as PostgreSQL NUMERIC without
    // rounding. Do not assume a target scale for unconstrained NUMBER.
    const auto &type = model.types.get(e.sqlType);
    if (type.family == TypeFamily::Decimal && type.precision && type.scale &&
        *type.precision >= 1 && *type.precision <= 38 && *type.scale >= 0 &&
        *type.scale <= *type.precision && type.opaqueName.empty() &&
        !type.arrayDimensions && !type.structured && type.flavor.empty()) return true;
  }
  if (exactNullSafeOperand(model, q, operand, referenceEngineDialect(CoreReferenceEngine::Postgres), true)) return true;
  const auto &literal = e.kind == ExprKind::Unary && (e.value == "-" || e.value == "+") &&
      e.operands.size() == 1 ? q.expressions.at(e.operands.front()) : e;
  if (literal.kind != ExprKind::Number) return false;
  const auto &text = literal.value;
  if (text.empty() || text.size() > 39 || text.find_first_not_of("0123456789.") != std::string::npos)
    return false;
  const auto dot = text.find('.');
  return dot == std::string::npos ? text.size() <= 38 :
      text.size() > 1 && text.find('.', dot + 1) == std::string::npos;
}

// PostgreSQL can apply a leading minus to only the day component,
// depending on IntervalStyle. Spell each component with its own sign.
// Never convert calendar months to days or a civil day to 24 hours.
bool lowerQualifiedInterval(DialectProfile profile, ModelExpression &expression, const ConversionChanges &change) {
  const auto value = exactQualifiedInterval(profile, expression);
  if (!value) return false;
  const auto &parts = value->components;
  const auto months = std::int64_t(parts[0]) * 12 + parts[1];
  if (months < -2147483647LL || months > 2147483647LL) return false;
  auto spec = *expression.interval;
  spec.leading = value->leading;
  spec.trailing = value->trailing;
  const auto last = spec.trailing == IntervalField::None ? spec.leading : spec.trailing;
  const int scale = spec.fractionalPrecision.value_or(6);
  // Even exact whole seconds must not silently lose a declared 7..9
  // digit type modifier. PostgreSQL accepts at most six fractional digits.
  if (scale > 6 || parts[6] % 1000) return false;
  std::string text;
  constexpr const char *units[] = {"years", "months", "days", "hours", "minutes", "seconds"};
  for (int i = static_cast<int>(spec.leading) - 1; i < static_cast<int>(last); ++i) {
    if (!text.empty()) text += ' ';
    if (parts[i] < 0 || (i == 5 && parts[6] < 0)) text += '-';
    text += std::to_string(std::abs(parts[i]));
    if (i == 5 && parts[6]) {
      text += '.';
      text += std::to_string(1000000000 + std::abs(parts[6])).substr(1, scale);
    }
    text += ' ';
    text += units[i];
  }
  spec.leadingPrecision.reset();
  if (last == IntervalField::Second) spec.fractionalPrecision = scale;
  const auto describe = [](const IntervalSpec &s, const std::string &literal) {
    auto out = "INTERVAL '" + literal + "' " + intervalFieldName(s.leading);
    if (s.leadingPrecision) {
      out += "(" + std::to_string(*s.leadingPrecision);
      if (s.leading == IntervalField::Second && s.fractionalPrecision)
        out += "," + std::to_string(*s.fractionalPrecision);
      out += ")";
    }
    if (s.trailing != IntervalField::None) out += std::string(" TO ") + intervalFieldName(s.trailing);
    if (s.fractionalPrecision && !(s.leading == IntervalField::Second && s.leadingPrecision))
      out += "(" + std::to_string(*s.fractionalPrecision) + ")";
    return out;
  };
  change(ConversionChangeKind::Type, expression.origin, describe(*expression.interval, expression.value),
         describe(spec, text));
  expression.value = std::move(text);
  expression.interval = std::make_shared<const IntervalSpec>(std::move(spec));
  return true;
}

// Mark eligible children before changing any expression. This keeps deeply
// nested COALESCE/NULLIF linear, and never trusts a cast added by a rewrite.
std::vector<bool> oracleNullTransfers(const ModelProgram &model, const ModelStatement &q) {
  const auto profile = model.sourceProfile(q);
  const bool dm = profile.extension == SqlExtension::Dameng;
  std::vector<bool> safe;
  for (std::size_t i = 1; i < q.expressions.size(); ++i) {
    const auto &e = q.expressions[i];
    if (e.kind != ExprKind::Call || e.name.size() != 1 || e.routineResolved ||
        (!e.nameQuoted.empty() && e.nameQuoted.front()) || e.distinct || e.extraOrEmpty().window ||
        e.extraOrEmpty().aggregateInputOrder || e.oracleOrEmpty().macroExpansion || e.oracleOrEmpty().collectionSubscript) continue;
    const auto name = asciiUpper(e.name.front());
    if (!oracleNullFunctionName(profile, name) || e.operands.size() < 2) continue;
    if (name == "NULLIF" && (e.operands.size() != 2 ||
        q.expressions.at(e.operands.front()).kind == ExprKind::Null)) continue;
    bool typed = false;
    const bool proven = std::all_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
      // Oracle 23ai can bind a HAVING argument to a projection. Verify the
      // expression that the grouping-alias pass will substitute later.
      const auto &use = q.expressions.at(id);
      if (!dm && use.outputColumn && *use.outputColumn < q.projections.size())
        id = q.projections[*use.outputColumn].expression;
      const auto &arg = q.expressions.at(id);
      if (arg.kind == ExprKind::Null) return true;
      typed = true;
      if (arg.kind == ExprKind::Call) {
        if (!dm && arg.name.size() == 1 && asciiUpper(arg.name.front()) == "COUNT" &&
            !arg.routineResolved && (arg.nameQuoted.empty() || !arg.nameQuoted.front()) &&
            !arg.oracleOrEmpty().macroExpansion && !arg.oracleOrEmpty().collectionSubscript && !arg.extraOrEmpty().window &&
            !arg.distinct && arg.operands.size() == 1 &&
            q.expressions.at(arg.operands.front()).kind == ExprKind::Star) return true;
        return !safe.empty() && id < i && safe[id];
      }
      if (dm) return portableIntegerLiteral(q, id).has_value();
      return oracleExactNumericOperand(model, q, id);
    });
    if (typed && proven) {
      if (safe.empty()) safe.resize(q.expressions.size());
      safe[i] = true;
    }
  }
  return safe;
}

bool oracleConditionPortable(const ModelProgram &model, const ModelStatement &q, ExprId id) {
  const auto numeric = [&](ExprId operand) { return oracleExactNumericOperand(model, q, operand); };
  // NOT preserves UNKNOWN. Keep it inside the truth test. Every operand
  // precedes its parent in the lowered model, even when NOT is repeated.
  while (id) {
    const auto &test = q.expressions.at(id);
    if (test.kind == ExprKind::Unary && test.value == "NOT" && test.operands.size() == 1 &&
        test.operands.front() < id) {
      id = test.operands.front();
      continue;
    }
    if (test.kind == ExprKind::In && !test.query && test.operands.size() > 1)
      return std::all_of(test.operands.begin(), test.operands.end(), numeric);
    return exactNumericPredicate(test, numeric);
  }
  return false;
}

// Lower before collecting predicate sites: a NULL-safe comparison inside IF
// is a search condition, even if the whole call is a projected value.
void lowerMySqlConditionals(const ModelProgram &model, ModelStatement &q,
                                   std::size_t nodeLimit, std::vector<Diagnostic> &errors,
                                   const ConversionChanges &change) {
  const auto size = q.expressions.size();
  std::vector<bool> converted;
  const auto integer = [&](ExprId id) {
    return (!converted.empty() && id < size && converted[id]) ||
           exactNullSafeOperand(model, q, id, referenceEngineDialect(CoreReferenceEngine::Postgres), true);
  };
  const auto predicate = [&](const ModelExpression &test) {
    return test.kind == ExprKind::Boolean || exactNumericPredicate(test, integer);
  };
  // Operands precede their parent in the lowered model. Only propagate
  // evidence for already verified nested calls, never for arbitrary routines.
  for (ExprId id = 1; id < size; ++id) {
    const auto &call = q.expressions[id];
    if (call.kind != ExprKind::Call || call.name.size() != 1 || call.routineResolved ||
        (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.distinct || call.extraOrEmpty().window) continue;
    const auto name = asciiUpper(call.name.front());
    if (dialectConversionTraits(model.sourceDialect).supportsMySqlNullIfAndCoalesceChecks && name == "NULLIF" && !mysqlNullIfPortable(model, q, call))
      issue(errors, call.origin, "NULLIF requires a repeatable operand and equivalent comparison, collation and result types");
    if (dialectConversionTraits(model.sourceDialect).supportsMySqlNullIfAndCoalesceChecks && name == "COALESCE" && !mysqlResultScalePortable(model, q, call.operands))
      issue(errors, call.origin, "COALESCE requires a typed result and matching decimal scales");
    const bool conditional = name == "IF";
    if ((!conditional && name != "IFNULL") || call.operands.size() != (conditional ? 3u : 2u)) continue;
    const auto left = call.operands[conditional ? 1 : 0], right = call.operands.back();
    const bool leftNull = q.expressions[left].kind == ExprKind::Null;
    const bool rightNull = q.expressions[right].kind == ExprKind::Null;
    if (leftNull && rightNull) continue;
    const bool integral = integer(left) && integer(right);
    if (!integral) {
      // PostgreSQL numeric preserves the scale of the selected literal.
      // MySQL aggregates scale across all branches, including skipped ones.
      if (!dialectConversionTraits(model.sourceDialect).supportsMySqlNullIfAndCoalesceChecks) continue;
      const auto a = mySqlDecimalLiteral(q, left), b = mySqlDecimalLiteral(q, right);
      if ((!leftNull && !a) || (!rightNull && !b) || (a && b && a->scale != b->scale)) continue;
    }
    ModelExpression result;
    result.origin = call.origin;
    result.type = call.type;
    result.sqlType = call.sqlType;
    result.operands = call.operands;
    if (conditional) {
      result.kind = ExprKind::Case;
      result.value = "searched";
      const auto condition = result.operands.front();
      const auto &test = q.expressions[condition];
      if (!predicate(test)) {
        if (!integer(condition) &&
            !(dialectConversionTraits(model.sourceDialect).supportsMySqlNullIfAndCoalesceChecks && mySqlDecimalLiteral(q, condition))) continue;
        if (q.expressions.size() + 2 > nodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, result.origin, "IF predicate rewrite exceeds expression node limit"});
          return;
        }
        // A nullable number is true exactly when it is nonzero. Comparing
        // once preserves UNKNOWN, which selects the ELSE branch.
        ModelExpression zero, comparison;
        zero.kind = ExprKind::Number;
        zero.value = "0";
        zero.type = ValueType::Integer;
        zero.origin = test.origin;
        comparison.kind = ExprKind::Binary;
        comparison.value = "<>";
        comparison.type = ValueType::Boolean;
        comparison.origin = test.origin;
        comparison.operands = {condition, static_cast<ExprId>(q.expressions.size())};
        q.expressions.push_back(std::move(zero));
        result.operands.front() = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(comparison));
        change(ConversionChangeKind::ConditionalExpression, result.origin, name, "CASE WHEN ... <> 0 THEN ... ELSE ... END");
      } else {
        change(ConversionChangeKind::ConditionalExpression, result.origin, name, "CASE WHEN ... THEN ... ELSE ... END");
      }
    } else {
      result.kind = ExprKind::Call;
      result.name = {"COALESCE"};
      result.nameQuoted = {false};
      change(ConversionChangeKind::ConditionalExpression, result.origin, name, "COALESCE");
    }
    q.expressions[id] = std::move(result);
    if (integral) {
      if (converted.empty()) converted.resize(size);
      converted[id] = true;
    }
  }
}

// COALESCE widens its result while SQL Server ISNULL keeps the first
// argument's type. Prove that no narrowing, truncation or re-evaluation can
// occur before accepting a bound column or explicit integer cast.
bool sqlServerIntegerFallback(const ModelProgram &model, const ModelStatement &q,
                                     const ModelExpression &call) {
  if (call.kind != ExprKind::Call || call.name.size() != 1 || asciiUpper(call.name.front()) != "ISNULL" ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.routineResolved || call.distinct ||
      call.extraOrEmpty().window || call.operands.size() != 2) return false;
  const auto width = [&](ExprId id) -> int {
    const auto &value = q.expressions.at(id);
    if (value.kind == ExprKind::Null) return 0;
    const auto &type = model.types.get(value.sqlType);
    if (!exactNullSafeOperand(model, q, id, referenceEngineDialect(CoreReferenceEngine::Postgres), true) ||
        type.family != TypeFamily::Integer || type.unsignedInteger != false ||
        (type.bits != 16 && type.bits != 32 && type.bits != 64)) return -1;
    return *type.bits;
  };
  const auto first = width(call.operands.front()), second = width(call.operands.back());
  return first >= 0 && second >= 0 && (!first || first >= second);
}

// PostgreSQL and SQL Server ignore NULL; MySQL propagates it. Never
// discard an expression or rely on the target's implicit string ordering.
void transferExtremum(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                             DialectProfile target, bool shadowed, std::vector<ModelExpression> &appended,
                             std::size_t limit, std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  const auto profile = model.sourceProfile(q);
  const auto from = extremumNulls(profile), to = extremumNulls(target);
  const auto name = asciiUpper(call.name.front());
  const auto facts = integerExtremum(profile, q, call, &model);
  const bool oracleNumber = dialectTypeTraits(profile).supportsOracleNumber && profile.extension == SqlExtension::None;
  if (shadowed || !facts || !facts->hasValue || to != ExtremumNulls::Ignore ||
      (oracleNumber && (!dialectSpecFor(target.dialect).isFamily(DialectFamily::Postgres) ||
                        q.expressions.at(call.operands.front()).kind == ExprKind::Null)) ||
      (dialectConversionTraits(target).maxCoalesceArgs > 0 && call.operands.size() > dialectConversionTraits(target).maxCoalesceArgs)) {
    issue(errors, call.origin, name + " requires proven integer comparisons, matching NULL rules and target arity");
    return;
  }
  call.name = {name == "GREAT" ? "GREATEST" : name};
  call.nameQuoted = {false};
  if (name == "GREAT")
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, call.name.front());
  if (from == to || from == ExtremumNulls::NonNullOnly) return;
  // Oracle returns NUMBER and MySQL returns a 64-bit integer for these
  // literals. Restore the result domain before any parent arithmetic.
  // All inputs have been proved nonthrowing, so a known NULL can replace
  // the whole expression without skipping side effects or errors.
  if (q.expressions.size() + appended.size() >= limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "extremum rewrite exceeds expression node limit"});
    return;
  }
  ModelExpression value;
  if (facts->resultIsNull) {
    value.kind = ExprKind::Null;
    value.type = ValueType::Null;
    value.origin = call.origin;
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, "NULL");
  } else value = call;
  ModelExpression cast;
  cast.kind = ExprKind::Cast;
  cast.origin = call.origin;
  cast.type = oracleNumber ? ValueType::Decimal : ValueType::Integer;
  cast.operands = {static_cast<ExprId>(q.expressions.size() + appended.size())};
  BasicTypeSpec<std::vector<std::string>> type;
  type.name = {oracleNumber ? "NUMERIC" : "BIGINT"};
  type.origin = call.origin;
  cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  appended.push_back(std::move(value));
  change(ConversionChangeKind::Type, call.origin, name, oracleNumber ? "CAST(... AS NUMERIC)" : "CAST(... AS BIGINT)");
  call = std::move(cast);
}

// CHOOSE indexes from one. A simple CASE evaluates its selector once. Do
// not synthesize a PostgreSQL integer cast for a decimal index: it rounds,
// whereas SQL Server truncates. Only normalize a proven literal index.
void lowerSqlServerChoice(const ModelProgram &model, const ModelStatement &q, ModelExpression &call,
                                 std::vector<ModelExpression> &appended, std::size_t limit,
                                 std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  if (call.operands.size() < 3 || call.extraOrEmpty().window || call.distinct || call.extraOrEmpty().aggregateInputOrder) {
    issue(errors, call.origin, "CHOOSE requires a scalar index and candidate values");
    return;
  }
  const auto selector = call.operands.front();
  const auto &index = q.expressions.at(selector);
  const auto position = sqlServerChoicePosition(q, call);
  const auto &type = model.types.get(index.sqlType);
  const bool bound = index.kind == ExprKind::Name && (type.bits == 16 || type.bits == 32) &&
                     !type.structured && type.flavor.empty() &&
                     exactNullSafeOperand(model, q, selector, referenceEngineDialect(CoreReferenceEngine::Postgres), true);
  if ((!position && !bound) || !sqlServerIntegerChoices(q, call, &model)) {
    issue(errors, call.origin, "CHOOSE needs a proven INT index and signed integer choices or NULL to preserve coercion and evaluation");
    return;
  }
  // A bare NULL selector would become text in PostgreSQL's simple CASE.
  // Ordinal zero matches no arm, just like a missing or NULL index.
  const bool normalize = position && !exactSignedIntegerLiteral(q, selector);
  const auto needed = call.operands.size() + std::size_t(normalize);
  if (q.expressions.size() + appended.size() + needed > limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "CHOOSE rewrite exceeds expression node limit"});
    return;
  }
  const auto append = [&](ModelExpression node) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    appended.push_back(std::move(node));
    return id;
  };
  const auto number = [&](std::size_t n, SourceRange origin) {
    ModelExpression literal;
    literal.kind = ExprKind::Number;
    literal.type = ValueType::Integer;
    literal.value = std::to_string(n);
    literal.origin = origin;
    return append(std::move(literal));
  };
  ModelExpression result;
  result.kind = ExprKind::Case;
  result.value = "simple";
  result.origin = call.origin;
  result.type = ValueType::Integer;
  result.sqlType = call.sqlType;
  result.operands.push_back(normalize ? number(*position, index.origin) : selector);
  for (std::size_t i = 1; i < call.operands.size(); ++i) {
    result.operands.push_back(number(i, q.expressions.at(call.operands[i]).origin));
    result.operands.push_back(call.operands[i]);
  }
  ModelExpression fallback;
  fallback.origin = call.origin;
  fallback.kind = ExprKind::Null;
  fallback.type = ValueType::Null;
  result.operands.push_back(append(std::move(fallback)));
  change(ConversionChangeKind::ConditionalExpression, call.origin, "CHOOSE", "CASE ... WHEN 1 THEN ... ELSE NULL END");
  if (normalize)
    change(ConversionChangeKind::Type, index.origin,
           index.kind == ExprKind::Null ? "CHOOSE NULL index" : "CHOOSE decimal index",
           *position ? "INT ordinal " + std::to_string(*position) : "no matching ordinal (0)");
  call = std::move(result);
}

void lowerNullFunction(const ModelStatement &q, ModelExpression &call, bool oracleNumber,
                                     std::vector<ModelExpression> &appended, std::size_t limit,
                                     std::vector<Diagnostic> &errors, const ConversionChanges &change) {
  const auto name = asciiUpper(call.name.front());
  const bool choose = name == "NVL2";
  if (name == "ISNULL" && q.expressions.at(call.operands.front()).kind == ExprKind::Null &&
      q.expressions.at(call.operands.back()).kind == ExprKind::Null) {
    // Only T-SQL admits a fully untyped pair through the mapping guard.
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {"INTEGER"};
    type.origin = call.origin;
    ModelExpression cast;
    cast.kind = ExprKind::Cast;
    cast.type = ValueType::Integer;
    cast.origin = call.origin;
    cast.operands = {call.operands.front()};
    cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    change(ConversionChangeKind::ConditionalExpression, call.origin, name, "CAST(NULL AS INTEGER)");
    call = std::move(cast);
    return;
  }
  const bool decode = name == "DECODE";
  const bool implicitNull = decode && call.operands.size() % 2 != 0;
  const auto tests = decode ? (call.operands.size() - 1) / 2 : std::size_t(choose);
  const auto needed = tests + std::size_t(implicitNull) + std::size_t(oracleNumber);
  if (q.expressions.size() + appended.size() + needed > limit) {
    errors.push_back({DiagnosticCode::ResourceLimit, call.origin, "null function rewrite exceeds expression node limit"});
    return;
  }
  const auto put = [&](ModelExpression expression) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    appended.push_back(std::move(expression));
    return id;
  };
  ModelExpression result;
  result.origin = call.origin;
  result.type = ValueType::Integer;
  if (decode) {
    // DECODE matches the first equal search and treats two NULLs as
    // equal in Oracle. A simple CASE would lose that match. Only literal
    // selectors reach this point, so repeating the selector is harmless.
    result.kind = ExprKind::Case;
    result.value = "searched";
    const auto key = call.operands.front();
    for (std::size_t i = 1; i + 1 < call.operands.size(); i += 2) {
      const auto search = call.operands[i];
      ModelExpression predicate;
      predicate.origin = q.expressions.at(search).origin;
      predicate.type = ValueType::Boolean;
      if (q.expressions.at(search).kind == ExprKind::Null) {
        predicate.kind = ExprKind::IsNull;
        predicate.value = "IS NULL";
        predicate.operands = {key};
      } else {
        predicate.kind = ExprKind::Binary;
        predicate.value = "=";
        predicate.operands = {key, search};
      }
      result.operands.push_back(put(std::move(predicate)));
      result.operands.push_back(call.operands[i + 1]);
    }
    if (implicitNull) {
      ModelExpression fallback;
      fallback.kind = ExprKind::Null;
      fallback.type = ValueType::Null;
      fallback.origin = call.origin;
      result.operands.push_back(put(std::move(fallback)));
    } else result.operands.push_back(call.operands.back());
  } else if (choose) {
    result.operands = call.operands;
    ModelExpression test;
    test.kind = ExprKind::IsNull;
    test.type = ValueType::Boolean;
    test.value = "IS NOT NULL";
    test.origin = q.expressions.at(call.operands.front()).origin;
    test.operands = {call.operands.front()};
    result.operands.front() = put(std::move(test));
    result.kind = ExprKind::Case;
    result.value = "searched";
  } else {
    result.kind = ExprKind::Call;
    result.name = {name == "NULLIF" ? "NULLIF" : "COALESCE"};
    result.nameQuoted = {false};
    result.operands = call.operands;
  }
  if (oracleNumber) {
    // Oracle integer literals belong to NUMBER. Restore the numeric domain
    // before the parent expression can apply PostgreSQL integer arithmetic.
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {"NUMERIC"};
    type.origin = call.origin;
    ModelExpression cast;
    cast.kind = ExprKind::Cast;
    cast.type = ValueType::Decimal;
    cast.origin = call.origin;
    cast.operands = {put(std::move(result))};
    cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    result = std::move(cast);
    change(ConversionChangeKind::Type, call.origin, "NUMBER", "NUMERIC");
  }
  if (name != "COALESCE" && name != "NULLIF")
    change(ConversionChangeKind::ConditionalExpression, call.origin, name,
           decode ? "CASE WHEN ... THEN ... ELSE ... END" :
           choose ? "CASE WHEN ... IS NOT NULL THEN ... ELSE ... END" : "COALESCE");
  call = std::move(result);
}

bool sqlServerNullSensitive(const ModelStatement &q, const ModelExpression &e, Dialect source) {
  const auto couldBeNull = [&](ExprId id) {
    const auto &value = q.expressions.at(id);
    switch (value.kind) {
    case ExprKind::Number:
    case ExprKind::Boolean:
    case ExprKind::BinaryLiteral: return false;
    case ExprKind::String: return dialectConversionTraits(source).emptyStringIsNull && value.value.empty();
    default: return true;
    }
  };
  if (e.kind == ExprKind::Case && e.value == "simple" && !e.operands.empty()) {
    if (!couldBeNull(e.operands.front())) return false;
    for (std::size_t i = 1; i + 1 < e.operands.size(); i += 2)
      if (couldBeNull(e.operands[i])) return true;
    return false;
  }
  if (e.kind == ExprKind::In || (e.kind == ExprKind::Quantified &&
      (e.value.rfind("= ", 0) == 0 || e.value.rfind("<> ", 0) == 0)))
    return e.query || std::any_of(e.operands.begin(), e.operands.end(), couldBeNull);
  if (e.kind != ExprKind::Binary || (e.value != "=" && e.value != "<>" && e.value != "!=")) return false;
  return std::any_of(e.operands.begin(), e.operands.end(), [&](ExprId id) {
    const auto &value = q.expressions.at(id);
    return value.kind == ExprKind::Null || value.kind == ExprKind::Parameter || value.kind == ExprKind::Variable ||
        (dialectConversionTraits(source).emptyStringIsNull && value.kind == ExprKind::String && value.value.empty());
  });
}
bool lowerSqlServerNullEquality(const ModelProgram &model, const ModelStatement &q,
                                      ModelExpression &expression, Dialect target) {
  if (expression.kind != ExprKind::Binary || expression.operands.size() != 2) return false;
  const auto left = expression.operands.front(), right = expression.operands.back();
  const bool leftNull = q.expressions.at(left).kind == ExprKind::Null;
  if (!leftNull && q.expressions.at(right).kind != ExprKind::Null) return false;
  const auto tested = leftNull ? right : left;
  if (!exactNullSafeOperand(model, q, tested, target)) return false;
  expression.kind = ExprKind::IsNull;
  expression.value = expression.value == "=" ? "IS NULL" : "IS NOT NULL";
  expression.operands = {tested};
  return true;
}

bool lowerLegacySqlServerComparison(const ModelStatement &q, ModelExpression &expression,
                                          std::vector<ModelExpression> &appended, std::size_t nodeLimit) {
  const auto a = expression.operands[0], b = expression.operands[1];
  const bool different = expression.value == "IS DISTINCT FROM";
  const bool nullA = q.expressions.at(a).kind == ExprKind::Null;
  const bool nullB = q.expressions.at(b).kind == ExprKind::Null;
  if (nullA || nullB) {
    expression.kind = ExprKind::IsNull;
    expression.value = different ? "IS NOT NULL" : "IS NULL";
    expression.operands = {nullA ? b : a};
    return true;
  }
  const bool constantA = exactSignedIntegerLiteral(q, a, false).has_value();
  const bool constantB = exactSignedIntegerLiteral(q, b, false).has_value();
  const auto comparison = different ? "<>" : "=";
  if (constantA && constantB) {
    expression.value = comparison;
    return true;
  }

  const auto used = q.expressions.size() + appended.size();
  const std::size_t needed = constantA || constantB ? 2 : different ? 9 : 8;
  if (used > nodeLimit || needed > nodeLimit - used) return false;
  const auto append = [&](ExprKind kind, const char *op, std::vector<ExprId> operands) {
    const auto id = static_cast<ExprId>(q.expressions.size() + appended.size());
    ModelExpression node;
    node.kind = kind;
    node.origin = expression.origin;
    node.value = op;
    node.operands = std::move(operands);
    node.type = ValueType::Boolean;
    appended.push_back(std::move(node));
    return id;
  };
  if (constantA || constantB) {
    const auto compare = append(ExprKind::Binary, comparison, {a, b});
    const auto test = append(ExprKind::IsNull, different ? "IS NULL" : "IS NOT NULL", {constantA ? b : a});
    expression.value = different ? "OR" : "AND";
    expression.operands = {compare, test};
    return true;
  }
  // SQL's UNKNOWN from ordinary equality must be masked in both directions.
  const auto equal = append(ExprKind::Binary, "=", {a, b});
  const auto nonNullA = append(ExprKind::IsNull, "IS NOT NULL", {a});
  const auto nonNullB = append(ExprKind::IsNull, "IS NOT NULL", {b});
  const auto bothNonNull = append(ExprKind::Binary, "AND", {nonNullA, nonNullB});
  const auto knownEqual = append(ExprKind::Binary, "AND", {equal, bothNonNull});
  const auto missingA = append(ExprKind::IsNull, "IS NULL", {a});
  const auto missingB = append(ExprKind::IsNull, "IS NULL", {b});
  const auto bothNull = append(ExprKind::Binary, "AND", {missingA, missingB});
  if (different) {
    const auto same = append(ExprKind::Binary, "OR", {knownEqual, bothNull});
    expression.kind = ExprKind::Unary;
    expression.value = "NOT";
    expression.operands = {same};
  } else {
    expression.value = "OR";
    expression.operands = {knownEqual, bothNull};
  }
  return true;
}

LanguageOptions conversionTargetLanguage(const ConversionOptions &options) {
  auto language = options.targetLanguage.value_or(options.language);
  if (!options.targetLanguage) language.extension = SqlExtension::None;
  if (options.language.extension == SqlExtension::OpenGauss && language.extension == SqlExtension::OpenGauss) {
    if (!language.openGaussMode) language.openGaussMode = options.language.openGaussMode;
    if (!language.openGaussVersion) language.openGaussVersion = options.language.openGaussVersion;
  }
  return language;
}

std::optional<WideCountIR> lowerWideCount(const ModelProgram &program,
                                               const ModelStatement &query,
                                               const ModelExpression &call) {
  if (!dialectSpecFor(program.sourceDialect).isFamily(DialectFamily::SqlServer) || call.routineResolved ||
      call.name.size() != 1 || call.operands.size() != 1)
    return std::nullopt;
  const auto builtin = builtinOperator(program.sourceProfile(), call.name, call.nameQuoted, 1);
  if (!builtin || builtin->name != "COUNT_BIG") return std::nullopt;
  const auto operand = call.operands.front();
  return WideCountIR{operand, query.expressions.at(operand).kind == ExprKind::Star, call.distinct};
}

bool renderWideCount(const WideCountIR &count, DialectProfile target, const ModelStatement &query,
                            ModelExpression &result, std::vector<ModelExpression> &appended,
                            std::size_t nodeLimit, bool windowed) {
  if (syntaxDialectTraits(target).isNativePostgres) {
    // PostgreSQL's native COUNT has the required return domain. DISTINCT still
    // needs a separate proof of equivalent equality semantics.
    if (count.distinct) return false;
    result.name = {"COUNT"};
    result.nameQuoted = {false};
    return true;
  }
  if (target.extension != SqlExtension::Dameng || count.distinct || windowed ||
      query.expressions.size() + appended.size() + (count.allRows ? 5 : 7) > nodeLimit)
    return false;
  const auto origin = result.origin;
  const auto append = [&](ExprKind kind, std::string value, std::vector<ExprId> operands) {
    const auto id = static_cast<ExprId>(query.expressions.size() + appended.size());
    ModelExpression expression;
    expression.kind = kind;
    expression.origin = origin;
    expression.value = std::move(value);
    expression.operands = std::move(operands);
    appended.push_back(std::move(expression));
    return id;
  };
  const auto setCastType = [](ModelExpression &expression, std::string name,
                              std::vector<TypeArgument> arguments) {
    BasicTypeSpec<std::vector<std::string>> type;
    type.name = {std::move(name)};
    type.arguments = std::move(arguments);
    expression.name = type.name;
    expression.nameQuoted = {false};
    expression.castType = std::make_shared<const decltype(type)>(std::move(type));
  };

  // Dameng COUNT's width is session-dependent. Accumulate decimal indicators
  // and narrow once at the end, preserving zero for an empty input group.
  const auto zero = append(ExprKind::Number, "0", {});
  auto indicator = append(ExprKind::Number, "1", {});
  if (!count.allRows) {
    const auto isNull = append(ExprKind::IsNull, "IS NULL", {count.operand});
    indicator = append(ExprKind::Case, "searched", {isNull, zero, indicator});
  }
  const auto wide = append(ExprKind::Cast, {}, {indicator});
  setCastType(appended.back(), "DECIMAL", {{TokenKind::Number, "38"}, {TokenKind::Number, "0"}});
  const auto sum = append(ExprKind::Call, {}, {wide});
  appended.back().name = {"SUM"};
  const auto coalesce = append(ExprKind::Call, {}, {sum, zero});
  appended.back().name = {"COALESCE"};
  result = ModelExpression{};
  result.kind = ExprKind::Cast;
  result.origin = origin;
  result.operands = {coalesce};
  setCastType(result, "BIGINT", {});
  return true;
}

// Unified frontend accessors delegating to the single declarative DialectSpec.
std::string canonicalTargetCastType(DialectProfile target, std::string_view rawType) {
  return dialectSpecFor(target).mapCastType(rawType);
}

std::string canonicalTargetFunction(DialectProfile target, std::string_view rawFn) {
  return dialectSpecFor(target).mapScalarFunction(rawFn);
}

std::string_view canonicalExceptKeyword(DialectProfile target) {
  return dialectSpecFor(target).exceptKeyword;
}

} // namespace quesail::sql::compiler::conversion_detail
