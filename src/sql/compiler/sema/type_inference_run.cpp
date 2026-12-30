#include "type_inference_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <cmath>
#include <cstdint>
namespace quesail::sql::compiler {
namespace type_inference_detail {

void TypeInferenceEngine::run(const std::vector<QueryId> &bindingOrder,
                            std::size_t startQuery, std::size_t startBinding) {
    startQuery_ = startQuery;
    if(c.names.localSymbols().size()>8192)limit("SQL local type context symbol limit exceeded");
    if (!c.names.localScope) for(const auto &symbol:c.names.locals) {
      auto inserted=localTypes.emplace(symbol.symbol,symbol.sqlType);
      if(!inserted.second && (!symbol.sqlType || !inserted.first->second || *symbol.sqlType!=*inserted.first->second))inserted.first->second.reset();
    }
    for(std::size_t i=startQuery;i<c.model.queries.size();++i) {
      auto &q=c.model.queries[i];states[i].resize(q.expressions.size());
      declarations(q);outerNullable(i);
      for (const auto &table : q.tables) {
        if (!table.spannerChangeRead) continue;
        for (const auto &argument : table.spannerChangeRead->arguments) {
          auto &value = q.expressions.at(argument.expression);
          if (value.kind == ExprKind::Parameter)
            value.sqlType = intern(spannerChangeReadArgumentType(c.dialect, argument.slot));
        }
      }
      if (q.target && q.target->definition && q.target->definition->db2BusinessPeriod) {
        const auto &table = *q.target->definition;
        const auto column = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &entry) {
          return entry.name == table.db2BusinessPeriod->start;
        });
        if (column != table.columns.end() && column->sqlType) {
          auto timestamp = *column->sqlType;
          timestamp.nullability = Nullability::Unknown;
          const auto seed = [&](const auto &portion) {
            if (!portion) return;
            for (auto id : {portion->from, portion->to})
              if (q.expressions.at(id).kind == ExprKind::Parameter) q.expressions.at(id).sqlType = intern(timestamp);
          };
          seed(q.ext().db2BusinessPortion);
          for (const auto &clause : q.mergeClauses) seed(clause.db2BusinessPortion);
        }
      }
      if (dialectTypeTraits(c.dialect).hasNetezzaTypeRules) {
        SqlType timestamp;
        timestamp.family = TypeFamily::Timestamp;
        timestamp.timeZone = TimeZoneKind::Without;
        for (const auto &table : q.tables) {
          tick(0);
          if (!table.netezzaTimeTravel) continue;
          for (const auto id : {table.netezzaTimeTravel->lower, table.netezzaTimeTravel->upper}) {
            if (id && q.expressions.at(id).kind == ExprKind::Parameter)
              q.expressions.at(id).sqlType = intern(timestamp);
          }
        }
      }
      if (dialectTypeTraits(c.dialect).hasHsqlDbTypeRules)
        for (const auto &expression : q.expressions) {
          tick(0);
          if (expression.kind != ExprKind::Cast || !expression.castType || expression.operands.size() != 1) continue;
          auto &input = q.expressions.at(expression.operands.front());
          if (input.kind != ExprKind::Parameter) continue;
          const auto declared = resolveDeclaredType(*expression.castType, c.model.sourceProfile(q), TypeUse::Cast);
          if (declared.error.empty()) input.sqlType = intern(declared.type);
        }
      if (dialectTypeTraits(DialectProfile{c.dialect, c.options.extension}).isTimesTenFamily &&
          (q.limitSyntax == LimitSyntax::TimesTenFirst || q.limitSyntax == LimitSyntax::TimesTenRows)) {
        SqlType integer;
        integer.family = TypeFamily::Integer;
        integer.bits = 32;
        integer.unsignedInteger = false;
        const auto seed = [&](ExprId id) {
          if (id && q.expressions.at(id).kind == ExprKind::Parameter)
            q.expressions.at(id).sqlType = intern(integer);
        };
        seed(q.limit);
        if (q.rowNumberRange) {
          seed(q.rowNumberRange->first);
          seed(q.rowNumberRange->last);
        }
      }
      if (dialectTypeTraits(c.dialect).supportsOracleNumber && c.options.extension == SqlExtension::None)
        for (const auto &choice : q.expressions) {
          tick(0);
          if (!choice.oracleOrEmpty().associativeIteration) continue;
          const auto &iteration = *choice.oracleOrEmpty().associativeIteration;
          const auto &first = iteration.controls.front();
          const auto add = [&](const auto &binding, bool index) {
            OracleIteratorTypeSource source;
            source.query = q.id;
            source.index = index;
            const auto input = choice.operands.at(first.first);
            if (first.source != OracleIteratorSource::Scalar || isOracleIteratorQuerySource(q.expressions.at(input)))
              source.expression = input;
            if (binding.declaredType) {
              source.declared = resolveDeclaredType(*binding.declaredType, referenceEngineDialect(CoreReferenceEngine::Oracle)).type;
              source.declaredRecord = oracleIteratorDeclaredRecord(q.context, *binding.declaredType);
            }
            oracleIteratorTypes.emplace(binding.symbol, std::move(source));
          };
          add(iteration.iterand, first.source == OracleIteratorSource::Indices || first.source == OracleIteratorSource::Pairs);
          if (iteration.valueIterand) add(*iteration.valueIterand, false);
        }
      if (c.options.extension == SqlExtension::ClickHouse)
        for (const auto &call : q.expressions) {
          tick(0);
          if (call.kind != ExprKind::Call || call.argumentCount() < 2) continue;
          const auto &lambda = q.expressions.at(call.operands.front());
          if (!lambda.duckDbOrEmpty().lambda || lambda.duckDbOrEmpty().lambda->size() + 1 != call.argumentCount()) continue;
          for (std::size_t i = 0; i < lambda.duckDbOrEmpty().lambda->size(); ++i)
            lambdaTypes.emplace(lambda.duckDbOrEmpty().lambda->at(i).symbol,
                                LambdaTypeSource{q.id, call.operands.at(i + 1), 0, false});
        }
      if (c.options.extension == SqlExtension::DuckDb)
        for (const auto &call : q.expressions) {
          tick(0);
          if (call.duckDbOrEmpty().columns && call.duckDbOrEmpty().columns->kind == DuckDbColumnSelectionKind::Lambda) {
            const auto &params = *q.expressions.at(call.operands.front()).duckDbOrEmpty().lambda;
            for (std::size_t index = 0; index < params.size(); ++index)
              lambdaTypes.emplace(params[index].symbol, LambdaTypeSource{q.id, 0, 0, index != 0, index == 0});
            continue;
          }
          if (call.kind != ExprKind::Call || call.argumentCount() < 2) continue;
          const auto function = duckDbLambdaFunction(call.name);
          const auto &lambda = q.expressions.at(call.operands[1]);
          if (!function || !lambda.duckDbOrEmpty().lambda) continue;
          const bool reduce = *function == DuckDbLambdaFunction::Reduce;
          const std::size_t inputs = reduce ? 2 : 1;
          for (std::size_t index = 0; index < lambda.duckDbOrEmpty().lambda->size(); ++index)
            lambdaTypes.emplace(lambda.duckDbOrEmpty().lambda->at(index).symbol,
                LambdaTypeSource{q.id, call.operands.front(),
                                 reduce && index == 0 && call.operands.size() == 3 ? call.operands[2] : ExprId{},
                                 index == inputs});
        }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && c.options.extension != SqlExtension::DuckDb)
        for (const auto &value:q.expressions) {
          tick(0);
          if ((value.kind != ExprKind::Cast && value.kind != ExprKind::TypeAnnotation) ||
              !value.castType || !value.castType->arrayDimensions ||
              value.operands.size()!=1 || q.expressions.at(value.operands.front()).kind!=ExprKind::ArrayConstructor ||
              q.expressions.at(value.operands.front()).query)
            continue;
          const auto declared=resolveDeclaredType(*value.castType,c.model.sourceProfile(q),TypeUse::Cast);
          if (!declared.error.empty()) continue;
          std::vector<ExprId> arrays{value.operands.front()};
          while (!arrays.empty()) {
            tick(0);
            const auto id=arrays.back();
            arrays.pop_back();
            if (!arrayCastTypes.emplace(std::make_pair(q.id,id),declared.type).second) continue;
            for (auto part:q.expressions.at(id).operands) {
              const auto &child=q.expressions.at(part);
              if (child.kind==ExprKind::ArrayConstructor && !child.query) arrays.push_back(part);
            }
          }
        }
    }
    const auto inferExpressions = [&] {
      // Query IDs are reserved before binding nested queries. Visit in
      // binding completion order so a chain of CTEs reuses inferred types.
      for (std::size_t idx = startBinding; idx < bindingOrder.size(); ++idx) {
        const auto query = bindingOrder[idx];
        const auto &q = c.model.queries.at(query - 1);
        for (const auto &binding : q.ext().couchbaseBindings)
          if (binding.value) expression(q.id, binding.value, 0);
        for (ExprId id = 1; id < q.expressions.size(); ++id) expression(q.id,id,0);
      }
    };
    const auto syncDerivedOutputTables = [&] {
      for (std::size_t i = startQuery; i < c.model.queries.size(); ++i) {
        auto &q = c.model.queries[i];
        if ((!q.valuesQuery && !q.setOperation) || q.tables.empty()) continue;
        auto &table = q.tables.front();
        if (!table.definition || q.projections.size() != table.definition->columns.size()) continue;
        auto updated = *table.definition;
        for (std::size_t col = 0; col < updated.columns.size(); ++col) {
          const auto &expr = q.expressions.at(q.projections[col].expression);
          const auto &inferred = c.model.types.get(expr.sqlType);
          if (expr.type != ValueType::Unknown) updated.columns[col].type = expr.type;
          if (inferred.family != TypeFamily::Unknown || !inferred.opaqueName.empty() ||
              inferred.structured || inferred.arrayDimensions) {
            updated.columns[col].type = valueCategory(inferred);
            updated.columns[col].sqlType = std::make_shared<const SqlType>(inferred);
          }
        }
        table.definition = std::make_shared<const TableDefinition>(std::move(updated));
      }
    };
    inferExpressions();
    syncDerivedOutputTables();
    if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) &&
        std::any_of(c.model.queries.begin() + startQuery, c.model.queries.end(), [](const auto &query) {
          return std::any_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
            return table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes;
          });
        }))
      for (std::size_t i = startQuery; i < c.model.queries.size(); ++i)
        validateSqlServerXmlContextNodes(c.model.queries[i]);
    for (std::size_t i = startQuery; i < c.model.queries.size(); ++i) {
      auto &q = c.model.queries[i];
      for (std::size_t t = 0; t < q.tables.size(); ++t)
        if (const auto &unpivot = q.tables[t].unpivot) {
          for (std::size_t field = 0; field < unpivot->descriptors.size(); ++field) unpivotDescriptor(q, t, field, 0);
          for (std::size_t field = 0; field < unpivot->measures.size(); ++field) unpivotMeasure(q, t, field, 0);
          auto &table = q.tables[t];
          if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && table.definition && table.definition->complete) {
            auto definition = *table.definition;
            const auto offset = unpivot->retainedOrdinals.size() + unpivot->descriptors.size();
            for (std::size_t field = 0; field < unpivot->measures.size(); ++field) {
              auto &column = definition.columns.at(offset + field);
              auto type = unpivotMeasure(q, t, field, 0);
              if (column.nonNullKnown) type.nullability = Nullability::NotNull;
              column.type = valueCategory(type);
              column.sqlType = std::make_shared<const SqlType>(std::move(type));
            }
            table.definition = std::make_shared<const TableDefinition>(std::move(definition));
          }
        }
    }
    if (parameterTypes() && c.diagnostics.empty()) {
      // The same constraint can type a parameter in SET and another
      // occurrence inside RETURNING, a CTE or a scalar subquery.
      valuesTypes.clear();
      trinoUnnestTypes.clear();
      googleSqlValueTypes.clear();
      sparkSourceTypes.clear();
      arrayShapes.clear();
      for (std::size_t i = startQuery; i < states.size(); ++i)
        std::fill(states[i].begin(), states[i].end(), 0);
      inferExpressions();
      syncDerivedOutputTables();
    }
    if (dialectTypeTraits(c.dialect).hasCubridCollections)
      for (std::size_t i = startQuery; i < c.model.queries.size(); ++i)
        validateCubridCollectionWrites(c.model.queries[i]);
    if (dialectTypeTraits(c.dialect).hasSnowflakeTypeSystem)
      for (std::size_t i = startQuery; i < c.model.queries.size(); ++i)
        validateSnowflakeFlatten(c.model.queries[i]);
    std::size_t lateTrinoFields = 0;
    for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
      auto &q = c.model.queries[qi];
      if (!q.hasCompositeExpansion) continue;
      auto &projections = q.kind == StatementKind::Select ? q.projections : q.returning;
      for (auto &projection : projections) {
        if (!projection.compositeFields) continue;
        auto fields = *projection.compositeFields;
        const auto &wildcard = q.expressions.at(projection.expression);
        if (wildcard.kind == ExprKind::TrinoRowWildcard) {
          const auto &written = projection.trinoWildcardAliases;
          const auto receiver = expression(q.id, wildcard.operands.front(), 0);
          if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Row && !receiver.arrayDimensions) {
            const auto &row = *receiver.structured;
            if (!fields.arityKnown) {
              if (row.fields.size() > c.options.limits.columnsPerQuery ||
                  row.fields.size() > c.options.limits.inferredColumns - lateTrinoFields)
                limit("Trino row expansion exceeds the inferred column budget");
              lateTrinoFields += row.fields.size();
              fields.complete = fields.arityKnown = true;
              for (std::size_t i = 0; i < row.fields.size(); ++i)
                fields.columns.push_back({i < row.names.size() ? row.names[i] : std::string{}});
            } else if (!written.empty() && row.fields.size() != written.size()) {
              const auto hasWidthError = std::any_of(c.diagnostics.begin(), c.diagnostics.end(), [&](const auto &diagnostic) {
                return diagnostic.code == DiagnosticCode::InvalidQueryShape && diagnostic.range.begin == wildcard.origin.begin;
              });
              if (!hasWidthError)
                c.report(DiagnosticCode::InvalidQueryShape, wildcard.origin,
                         "Trino row wildcard output alias count must match the ROW field count");
            }
          }
        }
        if (fields.arityKnown && fields.columns.size() != projection.compositeFields->columns.size())
          projection.compositeFields = std::make_shared<const TableDefinition>(fields);
        for (std::size_t i = 0; i < fields.columns.size(); ++i) {
          tick(0);
          auto type = projectedComposite(q, projection, i, 0);
          fields.columns[i].type = valueCategory(type);
          fields.columns[i].sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        projection.compositeFields = std::make_shared<const TableDefinition>(std::move(fields));
      }
    }
    if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        auto &q = c.model.queries[qi];
        if (q.ext().googleSqlValueTable) {
          auto output = std::make_shared<ModelGoogleSqlValueTable>(*q.ext().googleSqlValueTable);
          output->rowType = intern(googleSqlValueType(q, 0));
          q.mutExt().googleSqlValueTable = std::move(output);
        }
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.googleSqlUnnest) continue;
          const auto argument = table.googleSqlUnnest->syntax.expression;
          const auto input = expression(q.id, argument, 0);
          if (!input.arrayDimensions) {
            if (input.family != TypeFamily::Unknown || !input.opaqueName.empty() || input.structured)
              c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(argument).origin,
                       "GoogleSQL UNNEST requires an array argument");
            continue;
          }
          if (!table.definition || !table.definition->complete) continue;
          auto definition = *table.definition;
          for (std::size_t column = 0; column < definition.columns.size(); ++column) {
            tick(0);
            auto type = binding({index, column, q.id}, 0);
            definition.columns[column].type = valueCategory(type);
            definition.columns[column].nonNullKnown = type.nullability == Nullability::NotNull;
            definition.columns[column].sqlType = std::make_shared<const SqlType>(std::move(type));
          }
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
    if (dialectTypeTraits(c.dialect).hasSparkSqlTypeSystem)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        auto &q = c.model.queries[qi];
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.sparkGenerator || table.sparkGenerator->syntax.kind == SparkGeneratorKind::Custom) continue;
          const auto &columns = sparkSourceColumns(q, index, 0);
          if (!columns) continue;
          if (columns->size() > c.options.limits.columnsPerQuery) limit("row generator output column limit exceeded");
          if (!table.columnAliases.empty() && table.columnAliases.size() != columns->size()) {
            c.report(DiagnosticCode::InvalidQueryShape, table.sparkGenerator->syntax.origin,
                     "output alias count does not match its row generator");
            continue;
          }
          auto definition = *table.definition;
          definition.columns = *columns;
          definition.complete = definition.arityKnown = true;
          if (!table.columnAliases.empty())
            for (std::size_t i = 0; i < table.columnAliases.size(); ++i)
              definition.columns[i].name = table.columnAliases[i];
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
    if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        auto &q = c.model.queries[qi];
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.trinoUnnest || !table.definition) continue;
          const auto &columns = trinoUnnestColumns(q, index, 0);
          if (!columns) continue;
          if (!table.columnAliases.empty() && columns->size() != table.columnAliases.size()) {
            if (table.definition->columns.size() == table.columnAliases.size())
              c.report(DiagnosticCode::InvalidQueryShape, table.trinoUnnest->syntax.origin,
                       "Trino UNNEST alias count does not match its output");
            continue;
          }
          auto definition = *table.definition;
          definition.columns = *columns;
          if (!table.columnAliases.empty())
            for (std::size_t i = 0; i < definition.columns.size(); ++i)
              definition.columns[i].name = table.columnAliases[i];
          definition.complete = definition.arityKnown = true;
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
    if (dialectTypeTraits(c.dialect).usesUtf16CharLength)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        auto &q = c.model.queries[qi];
        for (auto &table : q.tables) {
          const auto &function = table.h2RowFunction;
          if (!function || function->kind != H2RowFunctionKind::Unnest || !table.definition) continue;
          auto definition = *table.definition;
          for (std::size_t i = 0; i < function->arguments.size(); ++i) {
            auto type = h2UnnestElement(q.id, function->arguments[i], 0);
            definition.columns[i].type = valueCategory(type);
            definition.columns[i].sqlType = std::make_shared<const SqlType>(std::move(type));
          }
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
    if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres))
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        auto &q = c.model.queries[qi];
        for (auto &t:q.tables)
          if (t.pivot) finalizePostgresPivot(q,t);
      }
    // An ARRAY key casts each JSON element, not the document as a
    // whole. Check the input after binding and inference, without guessing
    // whether an unknown column or an arbitrary string contains JSON.
    if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && c.options.extension == SqlExtension::None)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        const auto &q = c.model.queries[qi];
        if (!q.ddl) continue;
        const auto inspect = [&](const auto &keys) {
          for (const auto &key : keys) {
            if (!key.mysqlArray) continue;
            tick(0);
            const auto &cast = q.expressions.at(key.expression);
            if (cast.operands.size() != 1) continue;
            const auto &source = q.expressions.at(cast.operands.front());
            const auto &type = c.model.types.get(source.sqlType);
            if (source.kind == ExprKind::String && !possibleJsonLiteral(source.value, true))
              c.report(DiagnosticCode::InvalidQueryShape, source.origin, "多值索引的源字符串不是有效的 JSON 文档");
            else if (nonJsonMySqlType(type.family))
              c.report(DiagnosticCode::InvalidQueryShape, source.origin, "多值索引的输入需要 JSON 文档或 JSON 文本");
          }
        };
        inspect(q.ddl->keys);
        for (const auto &index : q.ddl->tableIndexes) inspect(index.keys);
        for (const auto &action : q.ddl->actions)
          if (action.index && !action.indexCreationSkipped) inspect(action.index->keys);
      }
    for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
      const auto &q = c.model.queries[qi];
      recursiveTypes(q);
      if (!dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) || q.kind != StatementKind::Create ||
          !q.ddl || q.ddl->object != ObjectKind::Index) continue;
      // The semantic walk runs before overload resolution. Recheck only
      // calendar calls whose volatility depends on their temporal inputs.
      if (dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres) {
        for (const auto &e : q.expressions) {
          tick(0);
          if (e.routineVolatility == FunctionVolatility::Stable && postgresCalendarCall(q, e))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "PostgreSQL index calendar expressions must be independent of the session time zone");
        }
      }
      for (const auto &key : q.ddl->keys) {
        tick(0);
        if (key.collation.empty()) continue;
        const auto &value = q.expressions.at(key.expression);
        if (definitelyNonCollatable(c.model.types.get(value.sqlType)))
          c.report(DiagnosticCode::InvalidQueryShape, key.collationOrigin,
                   "index COLLATE requires a collatable character expression");
      }
    }
    if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres))
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        const auto &q = c.model.queries[qi];
        for (const auto id:{q.limit,q.offset}) if (id) {
          tick(0);
          const auto &bound=q.expressions.at(id);
          const auto &type=c.model.types.get(bound.sqlType);
          const bool numeric=type.family==TypeFamily::Integer || type.family==TypeFamily::Numeric ||
              type.family==TypeFamily::Decimal || type.family==TypeFamily::Floating;
          if (type.arrayDimensions || bound.kind==ExprKind::Row ||
              (!numeric && type.family!=TypeFamily::Unknown && type.family!=TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                     "PostgreSQL pagination requires a value coercible to bigint");
        }
      }
    if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && c.options.extension == SqlExtension::None)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        const auto &q = c.model.queries[qi];
        for (const auto id : {q.limit, q.offset}) if (id) {
          tick(0);
          const auto &bound = q.expressions.at(id);
          const auto &type = c.model.types.get(bound.sqlType);
          const bool percentage = id == q.limit && q.limitUnit == RowLimitUnit::Percent;
          const bool numeric = type.family == TypeFamily::Integer || type.family == TypeFamily::Decimal ||
              type.family == TypeFamily::Numeric || type.family == TypeFamily::Floating;
          const bool text = type.family == TypeFamily::String || type.family == TypeFamily::Character ||
              type.family == TypeFamily::VarCharacter;
          const auto *literal = &bound;
          while (literal->kind == ExprKind::Unary && literal->operands.size() == 1 &&
                 (literal->value == "+" || literal->value == "-"))
            literal = &q.expressions.at(literal->operands.front());
          // T-SQL accepts a bare integer literal in bigint range even when its
          // usual scalar type is decimal because it is wider than int.
          const bool integerLiteral = literal->kind == ExprKind::Number &&
              literal->value.find_first_not_of("0123456789") == std::string::npos;
          if (!percentage && integerLiteral) {
            const auto significant = literal->value.find_first_not_of('0');
            const auto digits = significant == std::string::npos ? std::string_view{} :
                std::string_view(literal->value).substr(significant);
            constexpr std::string_view largest = "9223372036854775807";
            if (digits.size() > largest.size() || (digits.size() == largest.size() && digits > largest))
              c.report(DiagnosticCode::InvalidQueryShape, bound.origin, "SQL Server row count exceeds bigint range");
            continue;
          }
          if (type.arrayDimensions || bound.kind == ExprKind::Row ||
              (type.family != TypeFamily::Unknown &&
               (percentage ? !numeric && !text && type.family != TypeFamily::Boolean : type.family != TypeFamily::Integer)))
            c.report(DiagnosticCode::InvalidQueryShape, bound.origin, percentage
                ? "SQL Server TOP PERCENT requires a non-NULL value coercible to a number"
                : "SQL Server TOP, OFFSET and FETCH require a non-NULL integer");
        }
      }
    if (dialectTypeTraits(c.dialect).sqliteAffinityTyping)
      for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
        const auto &q = c.model.queries[qi];
        for (const auto id:{q.limit,q.offset}) if (id) {
          tick(0);
          const auto &bound=q.expressions.at(id);
          if (c.model.types.get(bound.sqlType).family==TypeFamily::Null)
            c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                     "SQLite pagination requires a non-NULL integer value");
          const auto *literal=&bound;
          while (literal->kind==ExprKind::Unary && literal->operands.size()==1 &&
                 (literal->value=="+" || literal->value=="-"))
            literal=&q.expressions.at(literal->operands.front());
          // Integer-valued REAL bounds are legal. Check only finite, safely
          // represented literal fractions; defer dynamic input/range coercion.
          if (literal->kind==ExprKind::Number && literal->value.size()<=128 &&
              literal->value.find_first_of(".eE")!=std::string::npos) {
            try {
              std::size_t consumed=0;
              const auto number=std::stod(literal->value,&consumed);
              if (consumed==literal->value.size() && std::isfinite(number) &&
                  std::abs(number)<=9007199254740991.0 && std::floor(number)!=number)
                c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                         "SQLite pagination literal cannot be losslessly converted to an integer");
            } catch (const std::exception &) {
              // Overflow and platform-dependent input parsing need native facts.
            }
          }
        }
      }
    for (std::size_t qi = startQuery; qi < c.model.queries.size(); ++qi) {
      const auto &q = c.model.queries[qi];
      for(const auto &window:q.namedWindows) {
        tick(0);ModelExpression declaration;declaration.extraMut().window=window.specification;declaration.origin=window.origin;
        declaration.operands.push_back(0);declaration.operands.insert(declaration.operands.end(),window.keys.begin(),window.keys.end());
        windowTypes(q,declaration);
      }
    }
  }

} // namespace type_inference_detail

using type_inference_detail::TypeInferenceEngine;
using namespace type_inference_detail;

SqlType detail::dorisProjectionType(Compilation &c, const ModelStatement &query, ExprId root) {
  std::size_t remaining = std::min<std::size_t>(c.options.limits.nodes, 4096);
  const auto project = [&](auto &&self, ExprId id, std::size_t depth) -> SqlType {
    if (!id || !remaining || depth > 32 || detail::lowCompilerStack()) return {};
    if ((--remaining & 127u) == 0) checkStop(c);
    const auto &e = query.expressions.at(id);
    if (e.sqlType) return c.model.types.get(e.sqlType);
    const auto columnType = [&](const ColumnBinding &binding) -> SqlType {
      if (binding.scope != query.id || binding.table >= query.tables.size()) return {};
      const auto &table = query.tables[binding.table].definition;
      if (!table || binding.column >= table->columns.size()) return {};
      const auto &field = table->columns[binding.column];
      auto type = field.sqlType ? *field.sqlType : categoryType(field.type);
      type.nullability = Nullability::Unknown; // The final pass accounts for outer joins.
      return type;
    };
    if (!e.extraOrEmpty().coalescedBindings.empty()) {
      // USING can expose one column from several tables. Only propagate
      // a shared shape, never a member list taken from an arbitrary side.
      if (e.extraOrEmpty().coalescedBindings.size() > remaining) return {};
      std::vector<SqlType> columns;
      columns.reserve(e.extraOrEmpty().coalescedBindings.size());
      for (const auto &binding : e.extraOrEmpty().coalescedBindings) {
        if (!remaining) return {};
        if ((--remaining & 127u) == 0) checkStop(c);
        auto type = columnType(binding);
        if (!dorisFitsCollection(type, dorisCollectionLimit, remaining)) return {};
        columns.push_back(std::move(type));
      }
      return common(columns);
    }
    if (e.binding) return columnType(*e.binding);
    if (e.castType) {
      auto result = resolveDeclaredType(*e.castType, c.model.sourceProfile(query), TypeUse::Cast);
      if (!result.error.empty()) return {};
      if (e.kind == ExprKind::Convert && e.value == "TRY_CAST")
        result.type.nullability = Nullability::Nullable;
      return result.type;
    }
    if (e.kind == ExprKind::Number) return mysqlNumericLiteral(e.value);
    if (e.kind == ExprKind::Null) return categoryType(ValueType::Null);
    if (e.kind == ExprKind::String) return categoryType(ValueType::String);
    if (e.kind == ExprKind::Boolean) return categoryType(ValueType::Boolean);
    std::string name;
    if (e.kind == ExprKind::Call && !e.routineResolved) {
      const auto op = builtinOperator(c.model.sourceProfile(query), e.name, e.nameQuoted, e.argumentCount());
      if (!op || !isDorisGrammar(op->nativeProfile) || !dorisCollectionFunction(op->name) ||
          e.operands.size() < op->minArguments || e.operands.size() > op->maxArguments ||
          (op->name == "STRUCT_ELEMENT" && dorisStructElementRemoved(c.options))) return {};
      name = op->name;
    } else if (e.kind == ExprKind::ArrayConstructor && !e.query) name = "ARRAY";
    else if (e.kind != ExprKind::Subscript) return {};
    if (e.operands.size() > remaining) return {};
    std::vector<SqlType> arguments;
    arguments.reserve(e.operands.size());
    for (auto child : e.operands) {
      if (!remaining) return {};
      arguments.push_back(self(self, child, depth + 1));
    }
    if (e.kind == ExprKind::Subscript || name == "ELEMENT_AT" || name == "STRUCT_ELEMENT")
      return dorisLookup(c, query, e, arguments, e.value == "." || name == "STRUCT_ELEMENT", DorisTypePass::Preview);
    return dorisConstructor(c, query, e, arguments, name, common, DorisTypePass::Preview);
  };
  return project(project, root, 0);
}

void inferSqlTypes(Compilation &compilation, const std::vector<QueryId> &bindingOrder,
                   std::size_t startQuery, std::size_t startBinding) {
  TypeInferenceEngine(compilation).run(bindingOrder, startQuery, startBinding);
  if (!dialectTypeTraits(compilation.dialect).hasTrinoTypeSystem) return;
  for (std::size_t qi = startQuery; qi < compilation.model.queries.size(); ++qi) {
    const auto &query = compilation.model.queries[qi];
    checkStop(compilation);
    if (!query.ext().trinoSession || query.ext().trinoSession->action != TrinoSessionAction::SetTimeZone ||
        !query.ext().trinoSession->value) continue;
    const auto &value = query.expressions.at(query.ext().trinoSession->value);
    const auto &type = compilation.model.types.get(value.sqlType);
    const bool dayTime = type.family == TypeFamily::Interval && type.intervalLeading != IntervalField::Year &&
                         type.intervalLeading != IntervalField::Month;
    const bool text = type.family == TypeFamily::VarCharacter || type.family == TypeFamily::String;
    if (type.family != TypeFamily::Unknown && ((!dayTime && !text) || type.arrayDimensions))
      compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                         "SET TIME ZONE requires a VARCHAR value or a day-time interval");
  }
}
SqlType postgresCycleMarkType(Compilation &c, const ModelExpression &mark, const ModelExpression &normal) {
  const auto typeOf = [&](const ModelExpression &entry) {
    switch (entry.kind) {
    case ExprKind::Number: return pgNumericLiteral(entry.value);
    case ExprKind::Boolean: return categoryType(ValueType::Boolean, Nullability::NotNull);
    case ExprKind::Null: return categoryType(ValueType::Null, Nullability::Nullable);
    case ExprKind::String: {
      auto type = categoryType(ValueType::String, Nullability::NotNull);
      type.flavor = "untyped-string-literal";
      return type;
    }
    case ExprKind::TypedLiteral:
      if (entry.castType) return resolveDeclaredType(*entry.castType, referenceEngineDialect(CoreReferenceEngine::Postgres), TypeUse::Literal).type;
      break;
    case ExprKind::Interval: {
      SqlType type;
      type.family = TypeFamily::Interval;
      return type;
    }
    default: break;
    }
    return SqlType{};
  };
  auto marked = typeOf(mark), unmarked = typeOf(normal);
  const auto markCategory = knownPgCategory(marked), defaultCategory = knownPgCategory(unmarked);
  if (markCategory && defaultCategory && markCategory != defaultCategory) {
    c.report(DiagnosticCode::InvalidQueryShape, normal.origin, "CYCLE mark and default must have a common PostgreSQL type");
    return {};
  }
  auto result = pgCommon({marked, unmarked});
  if (result.opaqueName == std::vector<std::string>{"json"} ||
      result.opaqueName == std::vector<std::string>{"pg_catalog", "json"})
    c.report(DiagnosticCode::InvalidQueryShape, mark.origin, "CYCLE mark type json has no inequality operator");
  if (result.family == TypeFamily::Boolean) {
    for (const auto *value : {&mark, &normal}) {
      if (value->kind != ExprKind::String) continue;
      const auto first = value->value.find_first_not_of(" \t\n\r\f\v");
      const auto last = value->value.find_last_not_of(" \t\n\r\f\v");
      const auto word = first == std::string::npos ? std::string{} :
          asciiUpper(std::string_view(value->value).substr(first, last - first + 1));
      static constexpr std::string_view valid[] = {"1", "0", "T", "TR", "TRU", "TRUE", "F", "FA", "FAL", "FALS", "FALSE",
          "Y", "YE", "YES", "N", "NO", "ON", "OF", "OFF"};
      if (std::find(std::begin(valid), std::end(valid), word) == std::end(valid))
        c.report(DiagnosticCode::InvalidQueryShape, value->origin, "CYCLE mark literal cannot be coerced to PostgreSQL boolean");
    }
  }
  return result;
}

} // namespace quesail::sql::compiler
