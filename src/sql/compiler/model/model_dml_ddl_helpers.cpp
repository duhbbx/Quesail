#include "model_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/cst/pure_cst_views.hpp"
#include <cstdint>

namespace quesail::sql::compiler::model_detail {

auto Lowering::derbyTableFunctionOutput(ModelExpression &call) -> TableDefinition {
    TableDefinition result;
    result.name = call.name.back();
    call.routineKind = RoutineKind::TableFunction;
    if (call.name.size() == 2 && call.name.front() == "SYSCS_DIAG" && call.name.back() == "SPACE_TABLE") {
      static constexpr std::pair<const char *, const char *> columns[] = {
          {"CONGLOMERATENAME", "VARCHAR(128)"}, {"ISINDEX", "SMALLINT"}, {"NUMALLOCATEDPAGES", "BIGINT"},
          {"NUMFREEPAGES", "BIGINT"}, {"NUMUNFILLEDPAGES", "BIGINT"}, {"PAGESIZE", "INTEGER"},
          {"ESTIMSPACESAVING", "BIGINT"}, {"TABLEID", "CHAR(36)"},
      };
      if (call.operands.size() > 2)
        c.report(DiagnosticCode::RoutineArgumentCount, call.origin, "Derby SPACE_TABLE expects zero to two arguments");
      for (const auto &[column, spelling] : columns) {
        auto type = catalogTypeFromText(derbySemanticDialect(), spelling).value_or(SqlType{});
        const auto notNull = std::string_view(column) != "CONGLOMERATENAME";
        type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
        result.columns.push_back({column, valueCategory(type), std::make_shared<const SqlType>(std::move(type)), notNull});
      }
      return result;
    }
    if (catalog) {
      const auto signatures = catalog->findRoutines(names, call.name, false);
      const RoutineDefinition *match = nullptr;
      for (const auto &routine : signatures) {
        checkStop(c);
        if (routine.minArguments > call.operands.size() ||
            (!routine.variadic && call.operands.size() > routine.maxArguments)) continue;
        if (match) {
          match = nullptr;
          break;
        }
        match = &routine;
      }
      if (match && match->tableResult) return *match->tableResult;
      if (match && match->kind == RoutineKind::Scalar)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin, "Derby TABLE requires a table-valued function");
      else if (signatures.empty() && catalog->routineLookupComplete(names, call.name, false))
        c.report(DiagnosticCode::UnknownRoutine, call.origin, "Derby table function was not found in the current catalog");
    }
    result.complete = result.arityKnown = false;
    return result;
  }

auto Lowering::firebirdProcedureOutput(const std::vector<std::string> &name,
                                                         std::size_t arguments, SourceRange origin, bool explicitCall) -> std::optional<TableDefinition> {
    if (name.empty() || name.size() > 2) return {};
    const auto package = name.size() == 2 ? name.front() : std::string{};
    const auto declared = std::find_if(names.routines.rbegin(), names.routines.rend(), [&](const auto &routine) {
      return routine.procedure && routine.name == name.back() && routine.packageName == package;
    });
    const auto available = declared != names.routines.rend() || !catalog
        ? std::vector<RoutineDefinition>{} : catalog->findRoutines(names, name, true);
    const auto *signature = declared != names.routines.rend() ? &*declared :
        available.size() == 1 ? &available.front() : nullptr;
    if (!signature && !explicitCall) return {};
    if (signature) {
      if (signature->kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "Firebird FROM requires a selectable stored procedure with SUSPEND");
      else if (arguments < signature->minArguments || arguments > signature->maxArguments)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "argument count does not match the Firebird procedure signature");
      if (signature->tableResult) return *signature->tableResult;
    } else if (catalog && catalog->routineLookupComplete(names, name, true)) {
      c.report(DiagnosticCode::UnknownRoutine, origin, "Firebird procedure not found in the current catalog");
    }
    TableDefinition shape;
    shape.name = name.back();
    shape.complete = shape.arityKnown = false;
    return shape;
  }

auto Lowering::postgresFunctionOutput(const ModelSelect &query, const ModelTable &table,
                                         ModelPostgresTableFunction &function) -> TableDefinition {
    TableDefinition result;
    result.name = table.alias;
    for (const auto &member : function.members) {
      checkStop(c);
      const auto &call = query.expressions.at(member.call);
      if (call.kind == ExprKind::PostgresMultiUnnest) {
        for (const auto argument : call.operands) {
          const auto &array = query.expressions.at(argument);
          const auto simpleArray = [&] {
            if (array.castType) {
              const auto type = resolveDeclaredType(*array.castType, c.dialect).type;
              return type.arrayDimensions && type.opaqueName.empty() && type.family != TypeFamily::Unknown;
            }
            if (array.binding && array.binding->scope == query.id) {
              const auto &bound = query.tables.at(array.binding->table).definition;
              const auto type = bound ? bound->columns.at(array.binding->column).sqlType : nullptr;
              return type && type->arrayDimensions && type->opaqueName.empty() && type->family != TypeFamily::Unknown;
            }
            return array.kind == ExprKind::ArrayConstructor && !array.query &&
                std::all_of(array.operands.begin(), array.operands.end(), [&](ExprId item) {
                  const auto kind = query.expressions.at(item).kind;
                  return kind == ExprKind::Number || kind == ExprKind::String || kind == ExprKind::Boolean || kind == ExprKind::Null;
                });
          };
          // Composite arrays can expose more than one output field. Leave
          // arity unverified when the element domain is unavailable.
          if (!simpleArray()) result.complete = result.arityKnown = false;
          if (result.columns.size() >= c.options.limits.columnsPerQuery)
            limit("multiple-array UNNEST output column limit exceeded");
          function.arrayOutputArguments.emplace_back(result.columns.size(), argument);
          result.columns.push_back({"unnest", ValueType::Unknown});
        }
        continue;
      }
      const auto kind = callKind(call, c.dialect);
      if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window ||
          kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin,
                 "an aggregate, window function or procedure cannot be used as a FROM function");
      const auto count = call.operands.size();
      const auto named = namedActuals(query, call.operands);
      std::vector<RoutineDefinition> candidates;
      const auto *script = c.options.extension == SqlExtension::DuckDb
          ? dynamic_cast<const ScriptContext *>(catalog) : nullptr;
      const auto macro = script ? script->duckDbMacro(names, call.name, true) : nullptr;
      if (catalog)
        for (auto &candidate : catalog->findRoutines(names, call.name, false)) {
          checkStop(c);
          if (count >= candidate.minArguments && (candidate.variadic || count <= candidate.maxArguments) &&
              namedActualsMatch(candidate, named))
            candidates.push_back(std::move(candidate));
        }
      auto *shape = macro ? macro->tableResult.get() :
          candidates.size() == 1 ? candidates.front().tableResult.get() : nullptr;
      const auto builtin = call.routineResolved && call.extraOrEmpty().routineSchema != "pg_catalog"
          ? std::optional<OperatorInfo>{}
          : builtinOperator(activeProfile(), call.name, call.nameQuoted, count);
      if (!shape && builtin && builtin->nativeTableResult &&
          call.routineResolved && call.extraOrEmpty().routineSchema == "pg_catalog")
        shape = builtin->nativeTableResult(c.options);
      const bool knownScalar = !shape && ((builtin && builtin->kind == RoutineKind::Scalar) ||
          ((call.extraOrEmpty().routineType || kind == RoutineKind::Scalar) &&
           (call.type != ValueType::Unknown || (call.extraOrEmpty().routineType && call.extraOrEmpty().routineType->family != TypeFamily::Unknown))));
      if (!member.columns.empty()) {
        if (shape || knownScalar)
          c.report(DiagnosticCode::InvalidQueryShape, member.columns.front().origin,
                   "a column definition list applies to a function returning anonymous record");
        std::set<std::string> fields;
        for (const auto &column : member.columns) {
          checkStop(c);
          if (!fields.insert(column.name).second)
            c.report(DiagnosticCode::DuplicateAlias, column.origin,
                     "duplicate function output column: " + column.name);
          auto type = resolveDeclaredType(column.type, c.dialect);
          if (!type.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, column.type.origin, type.error);
          result.columns.push_back({column.name, valueCategory(type.type),
                                     std::make_shared<const SqlType>(std::move(type.type))});
        }
      } else if (shape) {
        result.columns.insert(result.columns.end(), shape->columns.begin(), shape->columns.end());
        result.complete &= shape->complete;
        result.arityKnown &= shape->arityKnown;
      } else if (knownScalar || (builtin && builtin->kind == RoutineKind::TableFunction)) {
        const auto field = function.rowsFrom ? call.name.back() : table.alias;
        const auto type = call.type != ValueType::Unknown || !builtin ? call.type : builtin->fixedResult;
        result.columns.push_back({field, type, call.extraOrEmpty().routineType});
      } else {
        result.complete = false;
        result.arityKnown = false;
      }
      if (result.columns.size() > c.options.limits.columnsPerQuery)
        limit("function output column limit exceeded");
    }
    if (function.withOrdinality) {
      auto type = categoryType(ValueType::Integer);
      type.bits = 64;
      type.nullability = Nullability::NotNull;
      result.columns.push_back({"ordinality", ValueType::Integer,
                                std::make_shared<const SqlType>(std::move(type)), true});
    }
    return result;
  }

auto Lowering::sqlServerFunctionOutput(const ModelSelect &m, const ModelTable &table,
                                          const ModelSqlServerTableFunction &function, SourceRange origin) -> TableDefinition {
    TableDefinition output;
    output.name = table.alias.empty() ? table.name.back() : table.alias;
    using Kind = SqlServerRowFunction;
    const auto count = function.arguments.size();
    if (function.kind == Kind::XmlNodes) {
      if (count != 1)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "the XML nodes method requires one XQuery argument");
      else {
        const auto &argument = m.expressions.at(function.arguments.front());
        if (argument.kind != ExprKind::String)
          c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                   "the XML nodes method's XQuery argument must be a string literal");
      }
      if (!m.context.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
        c.report(DiagnosticCode::InvalidQueryShape, origin, "the XML nodes method requires SET QUOTED_IDENTIFIER ON");
      const auto &receiver = m.expressions.at(function.xmlReceiver);
      auto type = c.model.types.get(receiver.sqlType);
      if (receiver.sqlServerOrEmpty().scalar && m.context.sqlServerScalars &&
          *receiver.sqlServerOrEmpty().scalar < m.context.sqlServerScalars->size()) {
        if (const auto &declared = m.context.sqlServerScalars->at(*receiver.sqlServerOrEmpty().scalar).type) type = *declared;
      }
      if (receiver.localSymbol) {
        const auto local = std::find_if(m.context.localSymbols().begin(), m.context.localSymbols().end(),
            [&](const auto &symbol) { return symbol.symbol == receiver.localSymbol; });
        if (local != m.context.localSymbols().end() && local->sqlType) type = *local->sqlType;
      }
      const auto owner = sqlServerMethodOwner(type.opaqueName);
      if (owner != SqlServerMethodOwner::Xml) type = {};
      type.opaqueName = {"xml"};
      type.flavor = sqlServerXmlContextNode;
      type.nullability = Nullability::NotNull;
      output.columns.push_back({"node", ValueType::Unknown, std::make_shared<const SqlType>(std::move(type)), true});
      return output;
    }
    if (function.kind == Kind::UserDefined) {
      ModelExpression resolved;
      validateRoutine(table.name, count, false, origin, &resolved);
      if (resolved.routineResolved && resolved.routineKind != RoutineKind::Unknown &&
          resolved.routineKind != RoutineKind::TableFunction)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "FROM requires a table-valued function");
      if (catalog && resolved.routineKind == RoutineKind::TableFunction)
        for (const auto &routine : catalog->findRoutines(names, table.name, false))
          if (routine.tableResult && count >= routine.minArguments &&
              (routine.variadic || count <= routine.maxArguments))
            return *routine.tableResult;
      output.complete = false;
      output.arityKnown = false;
      return output;
    }
    if (function.fullText) {
      const auto &fts = *function.fullText;
      if (fts.relation.size() == 4 && !fts.relation.front().empty())
        c.report(DiagnosticCode::InvalidQueryShape, fts.relationOrigin,
                 "SQL Server full-text row sources cannot query a linked server");
      const auto source = sqlServerRelationCatalogName(fts.relation, names, catalog);
      if (catalog && !source.empty()) {
        const auto definition = catalog->findTable(names, source);
        if (!definition && catalog->tableLookupComplete(names, source))
          c.report(DiagnosticCode::UnknownTable, fts.relationOrigin,
                   "full-text source table or view not found in the supplied catalog");
        if (definition && definition->complete)
          for (const auto &column : fts.columns) {
            checkStop(c);
            const auto field = std::find_if(definition->columns.begin(), definition->columns.end(),
                [&](const auto &candidate) { return columnEquals(candidate.name, column.name); });
            if (field == definition->columns.end())
              c.report(DiagnosticCode::UnknownColumn, column.origin,
                       "column not found on the full-text source: " + column.name);
            else if (!possibleSqlServerFullTextColumn(field->type, field->sqlType.get()))
              c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                       "column type is ineligible for a SQL Server full-text index");
          }
      }
      auto rank = categoryType(ValueType::Integer, Nullability::NotNull);
      rank.bits = 32;
      rank.unsignedInteger = false;
      output.columns.push_back({"KEY", ValueType::Unknown,
          std::make_shared<const SqlType>(categoryType(ValueType::Unknown, Nullability::NotNull)), true});
      output.columns.push_back({"RANK", ValueType::Integer,
          std::make_shared<const SqlType>(std::move(rank)), true});
      return output;
    }
    const bool openJson = function.kind == Kind::OpenJson;
    if (count < (openJson ? 1u : 2u) || count > (openJson ? 2u : 3u))
      c.report(DiagnosticCode::RoutineArgumentCount, origin,
               std::string(sqlServerRowFunctionName(function.kind)) + " called with the wrong number of arguments");
    const auto add = [&](std::string name, SqlType type) {
      const auto category = valueCategory(type);
      output.columns.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
    };
    const auto integer = [](int bits) {
      auto type = categoryType(ValueType::Integer);
      type.bits = bits;
      type.unsignedInteger = false;
      return type;
    };
    const auto signedLiteral = [&](const ModelExpression &argument) {
      const auto *literal = &argument;
      bool negative = false;
      while (literal->kind == ExprKind::Unary && literal->operands.size() == 1 &&
             (literal->value == "-" || literal->value == "+")) {
        checkStop(c);
        if (literal->value == "-") negative = !negative;
        literal = &m.expressions.at(literal->operands.front());
      }
      return std::make_pair(literal, negative);
    };
    const auto argumentType = [&](std::size_t index) -> SqlType {
      if (index >= count) return {};
      const auto &argument = m.expressions.at(function.arguments[index]);
      if (argument.castType)
        return resolveDeclaredType(*argument.castType, c.dialect, TypeUse::Cast).type;
      if (argument.binding && argument.binding->scope == m.id) {
        const auto &binding = *argument.binding;
        const auto &definition = m.tables.at(binding.table).definition;
        if (definition && definition->columns.at(binding.column).sqlType)
          return *definition->columns.at(binding.column).sqlType;
      }
      if (argument.sqlServerOrEmpty().scalar && m.context.sqlServerScalars) {
        const auto &local = m.context.sqlServerScalars->at(*argument.sqlServerOrEmpty().scalar);
        if (local.type) return *local.type;
      }
      if (argument.localSymbol)
        for (const auto &local : m.context.localSymbols())
          if (local.symbol == argument.localSymbol && local.sqlType) return *local.sqlType;
      const auto [literal, negative] = signedLiteral(argument);
      if (literal->kind == ExprKind::Number) return sqlServerNumericLiteral(literal->value, negative);
      auto type = categoryType(argument.type);
      if (argument.kind == ExprKind::String) type.nationalCharacter = argument.extraOrEmpty().unicodeString;
      return type;
    };
    if (openJson && count == 2 && c.options.extension == SqlExtension::None) {
      const auto &path = m.expressions.at(function.arguments[1]);
      if (path.kind == ExprKind::Parameter &&
          featureStatus(c.dialect, c.options, SqlFeature::SqlServerOpenJsonVariablePath) == FeatureStatus::RequiresNewerVersion)
        c.report(DiagnosticCode::UnsupportedVersion, path.origin,
                 "a variable OPENJSON path requires SQL Server 2017 or later");
    }
    if (openJson && !function.columns.empty()) {
      std::set<std::string> namesSeen;
      for (const auto &column : function.columns) {
        checkStop(c);
        const auto resolved = resolveDeclaredType(column.type, c.dialect);
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, resolved.error);
        const auto name = asciiUpper(column.name);
        if (!namesSeen.insert(name).second)
          c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate OPENJSON output column: " + column.name);
        if (column.asJson && !sqlServerJsonFragmentType(column.type))
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "OPENJSON AS JSON requires nvarchar(max)");
        add(column.name, resolved.type);
      }
    } else if (openJson) {
      SqlType text;
      text.family = TypeFamily::VarCharacter;
      text.nationalCharacter = true;
      text.lengthUnit = LengthUnit::Utf16CodeUnits;
      auto key = text;
      key.length = 4000;
      text.flavor = "max";
      text.collation = argumentType(0).collation;
      add("key", std::move(key));
      add("value", std::move(text));
      add("type", integer(32));
    } else if (function.kind == Kind::StringSplit) {
      auto value = argumentType(0);
      const auto separator = argumentType(1);
      if (separator.nationalCharacter.value_or(false)) value.nationalCharacter = true;
      value.family = TypeFamily::VarCharacter;
      if (value.nationalCharacter)
        value.lengthUnit = *value.nationalCharacter ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
      add("value", std::move(value));
      if (count == 3) {
        const auto &ordinal = m.expressions.at(function.arguments[2]);
        if (c.options.extension == SqlExtension::None &&
            featureStatus(c.dialect, c.options, SqlFeature::SqlServerStringSplitOrdinal) == FeatureStatus::RequiresNewerVersion) {
          c.report(DiagnosticCode::UnsupportedVersion, ordinal.origin,
                   "the STRING_SPLIT enable_ordinal argument requires SQL Server 2022 or later");
          return output;
        }
        const auto [literal, negative] = signedLiteral(ordinal);
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto nonzero = spelling.find_first_not_of('0');
          if (nonzero != std::string_view::npos) {
            if (!negative && spelling.substr(nonzero) == "1") {
              add("ordinal", integer(64));
            } else {
              c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin,
                       "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
            }
          }
        } else if (ordinal.kind != ExprKind::Null) {
          if (literal->kind == ExprKind::Name || literal->kind == ExprKind::Parameter || literal->kind == ExprKind::String)
            c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin, "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
          output.complete = false;
          output.arityKnown = false;
        }
      }
    } else {
      SqlType outputType;
      int decimalWhole = 0, decimalScale = 0;
      bool decimalShapeKnown = true, allNull = count != 0;
      std::string decimalSpelling;
      for (std::size_t index = 0; index < count; ++index) {
        checkStop(c);
        const auto &argument = m.expressions.at(function.arguments[index]);
        const auto type = argumentType(index);
        allNull &= type.family == TypeFamily::Null;
        if (!type.opaqueName.empty() || type.family == TypeFamily::Unknown || type.family == TypeFamily::Numeric ||
            type.family == TypeFamily::Null) continue;
        const auto error = [&](const char *message) { c.report(DiagnosticCode::InvalidQueryShape, argument.origin, message); };
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Decimal) ||
            type.bits == 1) {
          error("GENERATE_SERIES expects tinyint, smallint, int, bigint, decimal or numeric arguments");
          continue;
        }
        if (outputType.family == TypeFamily::Unknown ||
            (outputType.family == TypeFamily::Integer && !outputType.bits && type.family == TypeFamily::Integer))
          outputType = type;
        if (outputType.family != type.family || (type.family == TypeFamily::Integer && outputType.bits &&
            type.bits && outputType.bits != type.bits)) {
          error("GENERATE_SERIES arguments must use the same SQL Server numeric type");
          continue;
        }
        if (type.family != TypeFamily::Decimal) continue;
        const auto written = argument.castType && argument.castType->name.size() == 1
            ? asciiUpper(argument.castType->name.front()) : std::string{};
        const auto literal = signedLiteral(argument).first->kind == ExprKind::Number;
        const auto spelling = written == "DECIMAL" || written == "DEC" ? "DECIMAL" :
            written == "NUMERIC" || literal ? "NUMERIC" : "";
        if (*spelling) {
          if (!decimalSpelling.empty() && decimalSpelling != spelling)
            error("GENERATE_SERIES requires matching DECIMAL or NUMERIC argument types");
          decimalSpelling = spelling;
        }
        if (!type.precision || !type.scale) decimalShapeKnown = false;
        else {
          decimalWhole = std::max(decimalWhole, *type.precision - *type.scale);
          decimalScale = std::max(decimalScale, *type.scale);
        }
      }
      if (allNull) outputType = integer(32);
      if (outputType.family == TypeFamily::Decimal) {
        if (decimalWhole + decimalScale > 38)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "GENERATE_SERIES combined decimal precision exceeds 38 digits");
        outputType.precision = decimalShapeKnown ? std::optional<int>{std::max(1, decimalWhole + decimalScale)} : std::nullopt;
        outputType.scale = decimalShapeKnown ? std::optional<int>{decimalScale} : std::nullopt;
      }
      outputType.nullability = Nullability::Unknown;
      add("value", std::move(outputType));
      if (count == 3) {
        const auto &step = m.expressions.at(function.arguments[2]);
        const auto *literal = signedLiteral(step).first;
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto mantissa = spelling.substr(0, spelling.find_first_of("eE"));
          if (mantissa.find_first_not_of("0.") == std::string_view::npos)
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "GENERATE_SERIES step must be nonzero");
        }
      }
    }
    return output;
  }

void Lowering::validateDistribution(const ModelDdl &ddl, StatementKind statement) {
    using Option = DistributionOptionKind;
    using Clustering = PrimaryKeyClustering;
    const auto error = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    std::set<Option> seen;
    std::optional<std::uint64_t> shards;
    const DistributionOption *preSplit = nullptr;
    for (const auto &option : ddl.distribution) {
      if (!seen.insert(option.kind).second)
        error(option.origin, "duplicate " + std::string(distributionOptionName(option.kind)));
      if (option.kind == Option::ShardRowIdBits) {
        shards = std::get<std::uint64_t>(option.value);
        if (*shards > 15) error(option.origin, "SHARD_ROW_ID_BITS must be between 0 and 15");
      } else if (option.kind == Option::PreSplitRegions) {
        preSplit = &option;
        if (std::get<std::uint64_t>(option.value) > 15)
          error(option.origin, "PRE_SPLIT_REGIONS must be between 0 and 15");
      } else if (option.kind == Option::Sharding) {
        const auto &mode = std::get<std::string>(option.value);
        if (std::find(oceanBaseTableGroupShardingModes.begin(), oceanBaseTableGroupShardingModes.end(), mode) ==
            oceanBaseTableGroupShardingModes.end())
          error(option.origin, "SHARDING must be NONE, PARTITION, or ADAPTIVE");
      }
    }
    if (!dialectSemanticTraits(c.dialect).isTiDb || ddl.object != ObjectKind::Table) return;

    const BasicConstraint<std::string, std::vector<std::string>> *primary = nullptr;
    const auto findPrimary = [&](const auto &constraint) {
      if (constraint.kind == ConstraintKind::PrimaryKey && !primary) primary = &constraint;
    };
    for (const auto &constraint : ddl.constraints) findPrimary(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) findPrimary(constraint);

    const bool creating = statement == StatementKind::Create;
    std::optional<std::uint64_t> randomShards;
    const auto checkColumn = [&](const auto &column) {
      if (!column.autoRandom) return;
      const auto &random = *column.autoRandom;
      const auto shardBits = random.shardBits.value_or(5);
      const auto rangeBits = random.rangeBits.value_or(64);
      if (randomShards) error(random.origin, "only one column may use AUTO_RANDOM");
      randomShards = shardBits;
      if (shardBits < 1 || shardBits > 15)
        error(random.origin, "AUTO_RANDOM shard bits must be between 1 and 15");
      if (rangeBits < 32 || rangeBits > 64)
        error(random.origin, "AUTO_RANDOM range bits must be between 32 and 64");
      if (!column.type.name.empty() &&
          (column.type.name.size() != 1 ||
           (asciiUpper(column.type.name.front()) != "BIGINT" && asciiUpper(column.type.name.front()) != "INT8")))
        error(random.origin, "AUTO_RANDOM requires a BIGINT column");
      const auto unsignedType = std::any_of(column.type.modifiers.begin(), column.type.modifiers.end(),
          [](const auto &word) { return asciiUpper(word) == "UNSIGNED" || asciiUpper(word) == "ZEROFILL"; });
      if (rangeBits <= 64 && shardBits <= 15 && rangeBits < shardBits + (unsignedType ? 27 : 28))
        error(random.origin, "AUTO_RANDOM must leave at least 27 auto-increment bits");
      if (column.defaultValue || column.generated || column.identity != IdentityKind::None)
        error(random.origin, "AUTO_RANDOM conflicts with DEFAULT, GENERATED or AUTO_INCREMENT");
      if (creating && (!primary || primary->columns.empty() ||
          !columnEquals(primary->columns.front(), column.name) ||
          primary->clustering == Clustering::Nonclustered))
        error(random.origin, "AUTO_RANDOM requires the first column of a clustered PRIMARY KEY");
    };
    for (const auto &column : ddl.definitions) checkColumn(column);
    for (const auto &action : ddl.actions)
      if (action.column) checkColumn(*action.column);

    if (shards.value_or(0) &&
        (randomShards || (primary && primary->clustering == Clustering::Clustered))) {
      const auto option = std::find_if(ddl.distribution.begin(), ddl.distribution.end(),
          [](const auto &value) { return value.kind == Option::ShardRowIdBits; });
      error(option->origin, "SHARD_ROW_ID_BITS requires an implicit row ID");
    }
    const auto splitBits = randomShards ? randomShards : shards;
    if (preSplit && splitBits && std::get<std::uint64_t>(preSplit->value) > *splitBits)
      error(preSplit->origin, "PRE_SPLIT_REGIONS exceeds the configured shard bits");
  }

void Lowering::applyRowMatch(const ModelRowMatch &syntax,ModelTable &table) {
    if (syntax.order.empty()) return;
    ModelRowMatch match = syntax;
    const auto input=table.definition;
    const auto field=[&](std::string_view name,SourceRange range)->const ColumnDefinition * {
      if (!input || !input->complete || !input->arityKnown) return nullptr;
      const auto found=std::find_if(input->columns.begin(),input->columns.end(),[&](const auto &value) {
        return columnEquals(value.name,name);
      });
      if (found!=input->columns.end()) return &*found;
      c.report(DiagnosticCode::UnknownColumn,range,"row pattern input column not found: "+std::string(name));
      return nullptr;
    };
    field(match.order,syntax.origin);
    if (const auto *test=field(match.testColumn,syntax.origin);test && test->sqlType) {
      const auto family=test->sqlType->family;
      if (test->sqlType->arrayDimensions || (family!=TypeFamily::Integer &&
          family!=TypeFamily::Decimal && family!=TypeFamily::Numeric))
        c.report(DiagnosticCode::InvalidQueryShape,syntax.origin,
                 "row pattern comparison needs a numeric input column");
    }
    TableDefinition output;
    output.name=table.alias.empty()?table.name.back():table.alias;
    output.kind=ObjectKind::View;
    if (match.partition) {
      const auto *column=field(*match.partition,syntax.origin);
      output.columns.push_back(column?*column:ColumnDefinition{*match.partition});
      if (columnEquals(*match.partition,match.measure))
        c.report(DiagnosticCode::DuplicateAlias,syntax.origin,
                 "row pattern measure duplicates the partition column");
    }
    const auto type=std::make_shared<const SqlType>(resolveAggregateType(c.dialect,"COUNT",{}).type);
    output.columns.push_back({match.measure,valueCategory(*type),type,true});
    chargeColumns(output.columns.size());
    table.matchInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.rowMatch=std::move(match);
  }

void Lowering::applyPivot(const ModelPivot &syntax, const std::unordered_map<ExprId, ExprId> &ids,
                  const ModelSelect &query, ModelTable &table) {
    auto pivot = std::make_shared<ModelPivot>(syntax);
    pivot->buckets.clear();
    const auto input = table.definition;
    const bool known = input && input->complete && input->arityKnown;
    const auto sourceColumn = [&](const auto &name, SourceRange range) -> std::optional<std::size_t> {
      if (name.empty()) return {};
      if (name.size() > 1) {
        const std::vector<std::string> prefix(name.begin(), name.end() - 1);
        const bool matches = pivot->inputAlias
            ? prefix.size() == 1 && relationEquals(prefix.front(), *pivot->inputAlias)
            : (prefix.size() == 1 && !table.name.empty() && relationEquals(prefix.front(), table.name.back())) ||
              (prefix.size() == table.name.size() && std::equal(prefix.begin(), prefix.end(), table.name.begin(),
                   [&](const auto &a, const auto &b) { return relationEquals(a, b); }));
        if (!matches) {
          c.report(DiagnosticCode::UnknownColumn, range, "PIVOT column is outside the input relation");
          return {};
        }
      }
      if (!known) return {};
      std::optional<std::size_t> found;
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        if (!columnEquals(name.back(), input->columns[i].name)) continue;
        if (found) {
          c.report(DiagnosticCode::AmbiguousColumn, range, "ambiguous PIVOT input column: " + name.back());
          return {};
        }
        found = i;
      }
      if (!found) c.report(DiagnosticCode::UnknownColumn, range, "PIVOT input column not found: " + name.back());
      return found;
    };
    std::set<std::size_t> consumed;
    for (std::size_t i=0;i<pivot->axes.size();++i) {
      checkStop(c);
      const auto axis=sourceColumn(std::vector<std::string>{pivot->axes[i]},syntax.origin);
      if (!axis) continue;
      if (!consumed.insert(*axis).second)
        c.report(DiagnosticCode::DuplicateAlias,syntax.origin,"PIVOT axis column is repeated");
      pivot->axisOrdinals.push_back(*axis);
    }
    pivot->argumentOrdinal = sourceColumn(pivot->argument, pivot->argumentOrigin);
    if (pivot->argumentOrdinal) consumed.insert(*pivot->argumentOrdinal);
    TableDefinition output;
    output.name = pivot->relationAlias.value_or(table.name.empty() ? std::string{} : table.name.back());
    output.kind = ObjectKind::View;
    output.complete = !pivot->axes.empty() && pivot->axisOrdinals.size()==pivot->axes.size() &&
        (pivot->argument.empty() || pivot->argumentOrdinal);
    output.arityKnown = output.complete;
    if (output.complete) {
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        pivot->groupingOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    SqlType measured;
    if (pivot->argumentOrdinal) {
      const auto &column = input->columns[*pivot->argumentOrdinal];
      measured = column.sqlType ? *column.sqlType : categoryType(column.type);
    }
    auto type = resolveAggregateType(c.dialect, pivot->aggregate, measured);
    if (!type.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, pivot->argumentOrigin, type.error);
    auto result = std::make_shared<const SqlType>(std::move(type.type));
    const auto literalHeading=[&](const auto &constant)->std::string {
      if (constant.kind==ExprKind::String && !constant.extraOrEmpty().unicodeString &&
          constant.value.find('\'')==std::string::npos)
        return "'"+constant.value+"'";
      if (!dialectSemanticTraits(c.dialect).isPostgres) return {};
      if (constant.kind==ExprKind::Number) return constant.value;
      if (constant.kind==ExprKind::Null) return "NULL";
      if (constant.kind==ExprKind::Unary && constant.operands.size()==1 &&
          (constant.value=="+" || constant.value=="-")) {
        const auto &number=query.expressions.at(constant.operands.front());
        if (number.kind==ExprKind::Number) return constant.value+number.value;
      }
      return {};
    };
    for (const auto &bucket : syntax.buckets) {
      checkStop(c);
      BasicPivotBucket<std::string> lowered{bucket.name, {}, bucket.origin};
      for (auto id:bucket.values) lowered.values.push_back(ids.at(id));
      if (!dialectSemanticTraits(c.dialect).isSqlServer && lowered.values.size()!=pivot->axes.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,bucket.origin,"PIVOT bucket width must equal the axis width");
        output.complete=false;
      }
      std::string heading;
      if (lowered.name) heading = *lowered.name;
      else {
        for (auto id:lowered.values) {
          const auto value=literalHeading(query.expressions.at(id));
          if (value.empty()) { heading.clear(); break; }
          if (!heading.empty()) heading+='_';
          heading+=value;
        }
      }
      if (heading.empty()) output.complete = false;
      if (pivot->aggregateAlias && !heading.empty()) heading += "_" + *pivot->aggregateAlias;
      if (!heading.empty() && std::any_of(output.columns.begin(), output.columns.end(), [&](const auto &col) {
            return columnEquals(col.name, heading);
          })) c.report(DiagnosticCode::DuplicateAlias, bucket.origin, "PIVOT produces a duplicate output column: " + heading);
      output.columns.push_back({std::move(heading), valueCategory(*result), result,
          dialectSemanticTraits(c.dialect).isPostgres && pivot->aggregate=="COUNT"});
      pivot->buckets.push_back(std::move(lowered));
    }
    if (output.columns.size() > c.options.limits.columnsPerQuery)
      limit("PIVOT output column limit exceeded");
    chargeColumns(output.columns.size());
    table.pivotInput=input;
    table.definition = std::make_shared<const TableDefinition>(std::move(output));
    table.alias = pivot->relationAlias.value_or(std::string{});
    table.pivot = std::move(pivot);
  }

void Lowering::applyUnpivot(const ModelUnpivot &syntax,const std::unordered_map<ExprId,ExprId> &ids,
                    const ModelSelect &query,ModelTable &table) {
    auto unpivot=std::make_shared<ModelUnpivot>(syntax);
    unpivot->inputs.clear();
    const auto input=table.definition;
    const bool known=input && input->complete && input->arityKnown;
    const bool oracle=dialectSemanticTraits(c.dialect).isOracle;
    const bool postgres=dialectSemanticTraits(c.dialect).isPostgres;
    std::set<std::size_t> consumed;
    std::vector<ValueType> categories(syntax.measures.size(),ValueType::Unknown);
    std::vector<bool> descriptorNotNull(syntax.descriptors.size(),true);
    std::map<std::string,std::pair<std::optional<std::size_t>,bool>> bindings;
    for (const auto &item:syntax.inputs) {
      checkStop(c);
      ModelUnpivot::Input lowered{item.columns, {}, item.origin};
      for (auto label:item.labels) lowered.labels.push_back(ids.at(label));
      unpivot->inputs.push_back(std::move(lowered));
      if (item.columns.size()!=syntax.measures.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT input tuple width must match the measure list");
        continue;
      }
      if (!item.labels.empty() && item.labels.size()!=syntax.descriptors.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT label tuple width must match the descriptor list");
        continue;
      }
      for (std::size_t i=0;i<item.labels.size();++i) {
        const auto &label=query.expressions.at(ids.at(item.labels[i]));
        if (label.kind==ExprKind::Null || (oracle && label.kind==ExprKind::String && label.value.empty()))
          descriptorNotNull[i]=false;
      }
      if (!known) continue;
      std::vector<std::size_t> ordinals;
      for (std::size_t j=0;j<item.columns.size();++j) {
        const auto &name=unpivot->inputs.back().columns[j];
        auto [binding,first]=bindings.try_emplace(name);
        auto &[ordinal,ambiguous]=binding->second;
        if (first)
          for (std::size_t i=0;i<input->columns.size();++i) {
            if ((i&63u)==0) checkStop(c);
            if (!columnEquals(name,input->columns[i].name)) continue;
            if (ordinal) { ambiguous=true; break; }
            ordinal=i;
          }
        if (!ordinal || ambiguous) {
          c.report(ambiguous?DiagnosticCode::AmbiguousColumn:DiagnosticCode::UnknownColumn,item.origin,
                   ambiguous?"ambiguous UNPIVOT input column: "+name:"UNPIVOT input column not found: "+name);
          continue;
        }
        consumed.insert(*ordinal);
        ordinals.push_back(*ordinal);
        const auto type=input->columns[*ordinal].type;
        if (type==ValueType::Unknown || type==ValueType::Null) continue;
        auto &category=categories[j];
        if (category==ValueType::Unknown) category=type;
        else if (category!=type) {
          const auto numeric=[](ValueType kind) { return kind==ValueType::Integer || kind==ValueType::Decimal; };
          if ((oracle || postgres) && numeric(category) && numeric(type)) category=ValueType::Decimal;
          else c.report(DiagnosticCode::InvalidQueryShape,item.origin,
                        "UNPIVOT input columns for one measure have incompatible types");
        }
      }
      if (ordinals.size()==item.columns.size()) unpivot->inputOrdinals.push_back(std::move(ordinals));
    }
    TableDefinition output;
    output.name=unpivot->relationAlias.value_or(table.name.empty()?std::string{}:table.name.back());
    output.kind=ObjectKind::View;
    output.complete=known && unpivot->inputOrdinals.size()==syntax.inputs.size();
    output.arityKnown=output.complete;
    if (output.complete) {
      for (std::size_t i=0;i<input->columns.size();++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        unpivot->retainedOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    const auto add=[&](const std::string &name,SourceRange origin,SqlType type,bool nonNull) {
      if (std::any_of(output.columns.begin(),output.columns.end(),[&](const auto &field) {
            return columnEquals(field.name,name);
          }))
        c.report(DiagnosticCode::DuplicateAlias,origin,"UNPIVOT output column conflicts with another column: "+name);
      type.nullability=nonNull?Nullability::NotNull:Nullability::Nullable;
      const auto category=valueCategory(type);
      output.columns.push_back({name,category,std::make_shared<const SqlType>(std::move(type)),nonNull});
    };
    auto textLabel=catalogTypeFromText(c.dialect,postgres?"TEXT":oracle?"VARCHAR2(128)":"NVARCHAR(128)").value_or(SqlType{});
    if (oracle) textLabel.length.reset();
    for (std::size_t i=0;i<syntax.descriptors.size();++i)
      add(unpivot->descriptors[i],syntax.origin,oracle?SqlType{}:textLabel,descriptorNotNull[i]);
    const bool measureNotNull=syntax.measures.size()==1 && !unpivot->includeNulls.value_or(false);
    for (std::size_t i=0;i<syntax.measures.size();++i)
      add(unpivot->measures[i],syntax.origin,categoryType(categories[i]),measureNotNull);
    chargeColumns(output.columns.size());
    table.unpivotInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.alias=unpivot->relationAlias.value_or(std::string{});
    table.unpivot=std::move(unpivot);
  }

auto Lowering::postgresJsonTableColumns(const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &syntax,
                           const std::unordered_map<ExprId, ExprId> &ids, TableDefinition &output,
                           std::set<std::string> &seen, bool nested) -> std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> {
    using Kind = JsonTableColumnKind;
    const auto registerName = [&](const std::string &name, SourceRange range) {
      if (!seen.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, range, "duplicate JSON_TABLE column or path name: " + name);
      return name;
    };
    std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> result;
    bool seenOrdinality = false;
    for (const auto &source : syntax) {
      checkStop(c);
      auto &column = result.emplace_back(source);
      column.children.clear();
      column.onEmpty.fallback = ids.at(source.onEmpty.fallback);
      column.onError.fallback = ids.at(source.onError.fallback);
      if (source.kind == Kind::Nested) {
        if (source.pathName) column.pathName = registerName(*source.pathName, source.origin);
        continue;
      }
      chargeColumns(1);
      column.name = registerName(*source.name, source.origin);
      const bool ordinality = source.kind == Kind::Ordinality;
      SqlType type;
      if (ordinality) {
        if (seenOrdinality)
          c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                   "only one FOR ORDINALITY column is allowed in the same COLUMNS list");
        seenOrdinality = true;
        type = categoryType(ValueType::Integer);
        type.bits = 32;
        type.unsignedInteger = false;
      } else {
        column.type = source.type;
        const auto declared = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
        if (declared.error.empty()) type = declared.type;
        else c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, declared.error);
      }
      const bool notNull = ordinality && !nested;
      type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
      output.columns.push_back({*column.name, valueCategory(type),
                                std::make_shared<const SqlType>(std::move(type)), notNull});
    }
    // PostgreSQL exposes a path's own columns before the sibling child paths,
    // even when a NESTED declaration precedes a regular column in the source.
    for (std::size_t i = 0; i < syntax.size(); ++i)
      if (syntax[i].kind == Kind::Nested)
        result[i].children = postgresJsonTableColumns(syntax[i].children, ids, output, seen, true);
    return result;
  }

auto Lowering::jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> &syntax,
                   TableDefinition &output, std::set<std::string> &seen, bool complemented) -> std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> {
    std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> result;
    for (const auto &source : syntax) {
      checkStop(c);
      BasicJsonTableColumn<std::string, std::vector<std::string>> column = source;
      column.children.clear();
      if (source.kind == JsonTableColumnKind::Nested) {
        column.children = jsonTableColumns(source.children, output, seen, true);
      } else {
        chargeColumns(1);
        if (!seen.insert(asciiUpper(*column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, source.origin,
                   "duplicate JSON_TABLE output column: " + *column.name);
        ColumnDefinition field;
        field.name = *column.name;
        if (source.kind == JsonTableColumnKind::Ordinality) {
          field.type = ValueType::Integer;
          SqlType type;
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = true;
          field.sqlType = std::make_shared<const SqlType>(std::move(type));
          field.nonNullKnown = !complemented;
        } else {
          column.type = source.type;
          const auto resolved = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, resolved.error);
          field.type = typeCategory(column.type.name, c.dialect);
          field.sqlType = std::make_shared<const SqlType>(resolved.type);
        }
        output.columns.push_back(std::move(field));
      }
      result.push_back(std::move(column));
    }
    return result;
  }

void Lowering::finishValuesOutput(ModelSelect &q) {
    auto output = *q.tables.front().definition;
    auto &columns = output.columns;
    for (auto &column : columns) column.type = ValueType::Null;
    for (const auto &row : q.rows) {
      checkStop(c);
      if (row.size() != columns.size()) {
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions[row.front()].origin,
                 "VALUES rows have different numbers of columns");
        continue;
      }
      for (std::size_t i = 0; i < row.size(); ++i) {
        const auto *cellExpr = &q.expressions[row[i]];
        while (cellExpr->kind == ExprKind::Unary && cellExpr->operands.size() == 1 &&
               (cellExpr->value == "+" || cellExpr->value == "-"))
          cellExpr = &q.expressions[cellExpr->operands.front()];
        const auto cell = cellExpr->kind == ExprKind::Number ? cellExpr->type : q.expressions[row[i]].type;
        auto &column = columns[i].type;
        if (dialectSemanticTraits(c.dialect).isTrino) {
          auto &fact = columns[i].sqlType;
          if (&row == &q.rows.front()) {
            auto type = earlyRowSourceType(q, row[i]);
            if (type.arrayDimensions || type.structured) fact = std::make_shared<const SqlType>(std::move(type));
          } else if (fact && cell != ValueType::Null && *fact != earlyRowSourceType(q, row[i])) {
            fact.reset();
          }
        }
        if (column == ValueType::Null) column = cell;
        else if (cell != ValueType::Null && column != cell) {
          const bool numbers = (column == ValueType::Integer && cell == ValueType::Decimal) ||
                               (column == ValueType::Decimal && cell == ValueType::Integer);
          column = numbers ? ValueType::Decimal : ValueType::Unknown;
        }
      }
    }
    for (std::size_t i = 0; i < columns.size(); ++i)
      q.expressions[q.projections[i].expression].type = columns[i].type;
    q.tables.front().definition = std::make_shared<const TableDefinition>(std::move(output));
  }

auto Lowering::lowerPostgresRecursiveView(const ModelStatement &syntax, const Ctes &parent, const Frames &outer) -> QueryId {
    // CREATE RECURSIVE VIEW s.v (x) AS ... binds like an implicit
    // WITH RECURSIVE v(x) AS (...) SELECT x FROM v. Keep the original query
    // and offsets; don't invent SELECT tokens or expose a CTE to siblings.
    const auto &view = *syntax.ddl;
    if (view.columns.size() > c.options.limits.columnsPerQuery)
      limit("递归视图列数超过限制");
    ModelStatement::CTE self;
    self.name = view.name.back();
    for (std::size_t i = 0; i < view.columns.size(); ++i) { self.columns.push_back(view.columns[i]); self.columnOrigins.push_back(view.parseOrigins && i < view.parseOrigins->columns.size() ? view.parseOrigins->columns[i] : view.nameOrigin); }
    self.query = syntax.source;
    self.origin = view.parseOrigins && !view.parseOrigins->columns.empty() ? SourceRange{view.nameOrigin.begin, view.parseOrigins->columns.back().end} : view.nameOrigin;
    Ctes scope{parent.visibleScope(), {}};
    // A placeholder shadows an equally named catalog relation in the seed.
    // A schema-qualified relation never resolves through this binding.
    scope.local[cteKey(self.name)] = {};
    return run(parsed.query(self.query), scope, outer, &self);
  }

void Lowering::deduplicateDuckDbColumns(TableDefinition &definition) {
    if (c.options.extension != SqlExtension::DuckDb) return;
    std::map<std::string, std::size_t> used;
    for (auto &column : definition.columns) {
      checkStop(c);
      if (column.name.empty()) continue;
      const auto key = asciiUpper(column.name);
      auto [entry, inserted] = used.try_emplace(key, 1);
      if (inserted) continue;
      for (;;) {
        checkStop(c);
        auto candidate = column.name + "_" + std::to_string(entry->second++);
        if (!used.try_emplace(asciiUpper(candidate), 1).second) continue;
        column.name = std::move(candidate);
        break;
      }
    }
  }

void Lowering::renamePostgresRelationColumns(const ModelTable &source, ModelTable &table) {
    table.columnAliases = source.columnAliases;
    const SourceRange range = source.columnAliasOrigins.empty() ? source.sourceRange
        : SourceRange{source.columnAliasOrigins.front().begin, source.columnAliasOrigins.back().end};
    // Two scans of a CTE may expose different names. Never mutate its shared
    // shape or the catalog. Without a known shape only the prefix is known.
    chargeColumns(std::max(table.columnAliases.size(),
                           table.definition ? table.definition->columns.size() : std::size_t{0}));
    TableDefinition shape;
    if (table.definition) shape = *table.definition;
    else shape.complete = shape.arityKnown = false;
    const bool complete = shape.complete;
    applyDerivedColumnAliases(shape, table.columnAliases, range);
    if (!table.query && !complete) shape.complete = false;
    if (!shape.arityKnown) {
      shape.primaryKeyKnown = false;
      shape.primaryKey.clear();
      shape.strictUniqueKeys.clear();
    } else if (!shape.primaryKey.empty() || !shape.strictUniqueKeys.empty()) {
      // Map keys in one pass by original position, including swaps like
      // t(b, a). A repeated output label cannot prove uniqueness by name.
      std::map<std::string_view, std::string_view> renamed;
      std::map<std::string_view, std::size_t> labels;
      for (std::size_t i = 0; i < shape.columns.size(); ++i) {
        const auto &label = shape.columns[i].name;
        ++labels[label];
        renamed.emplace(table.definition->columns[i].name, label);
      }
      const auto remap = [&](auto &key) {
        for (auto &column : key) {
          const auto it = renamed.find(column);
          if (it == renamed.end() || labels.at(it->second) != 1) return false;
          column = it->second;
        }
        return true;
      };
      if (!remap(shape.primaryKey)) shape.primaryKey.clear();
      auto &keys = shape.strictUniqueKeys;
      for (auto &key : keys)
        if (!remap(key)) key.clear();
      keys.erase(std::remove_if(keys.begin(), keys.end(), [](const auto &key) { return key.empty(); }), keys.end());
    }
    table.definition = std::make_shared<const TableDefinition>(std::move(shape));
  }

void Lowering::applyDerivedColumnAliases(TableDefinition &definition, const std::vector<std::string> &aliases,
                                 SourceRange origin) {
    const bool exact = !dialectSemanticTraits(c.dialect).isPostgres;
    if (definition.arityKnown && (aliases.size() > definition.columns.size() ||
                                 (exact && aliases.size() != definition.columns.size()))) {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "derived column alias count does not match the query output");
      return;
    }
    if (!definition.arityKnown) {
      // An unresolved wildcard can shift all later expressions. Do not
      // attach their inferred types to the declared names by position.
      definition.columns.assign(aliases.size(), ColumnDefinition{});
      definition.arityKnown = exact;
    }
    for (std::size_t i = 0; i < aliases.size(); ++i)
      definition.columns[i].name = aliases[i];
    definition.complete = definition.arityKnown &&
        std::all_of(definition.columns.begin(), definition.columns.end(),
                    [](const auto &column) { return !column.name.empty(); });
    if (exact && !dialectSemanticTraits(c.dialect).isTrino) {
      std::set<std::string> names;
      for (const auto &alias : aliases)
        if (!names.insert(dialectSemanticTraits(c.dialect).isMySql ? asciiUpper(alias) : alias).second) {
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate derived column alias: " + alias);
          break;
        }
    }
  }

void Lowering::applySqliteBooleanOutputNames(TableDefinition &definition) const {
    if (!dialectSemanticTraits(c.dialect).isSqlite) return;
    bool adjusted = false;
    for (std::size_t i = 0; i < definition.columns.size(); ++i) {
      auto &name = definition.columns[i].name;
      const auto word = asciiUpper(name);
      if (word != "TRUE" && word != "FALSE") continue;
      adjusted = true;
      if (definition.arityKnown) name = "column" + std::to_string(i + 1);
      else name.clear();
    }
    if (!adjusted) return;
    // The engine disambiguates duplicate output names with additional suffixes.
    // Preserve incomplete shape when such suffixes would need to be inferred.
    std::set<std::string> names;
    for (const auto &column : definition.columns)
      if (column.name.empty() || !names.insert(asciiUpper(column.name)).second) {
        definition.complete = false;
        break;
      }
  }

auto Lowering::validateRecursiveMember(const ModelStatement &syntax, const ModelSelect &member,
                               QueryId owner) -> bool {
    const auto references = std::count_if(member.tables.begin(), member.tables.end(),
        [&](const auto &table) { return table.workingTableOf == owner; });
    if (!references) return false;
    const auto features = inspectQueryFeatures(member, c.dialect, c.options.limits.nodes,
                                               c.options.shouldStop);
    if (!features) limit("recursive member feature inspection limit exceeded");
    if (dialectSemanticTraits(activeProfile()).isNativePostgres) {
      // The working relation is forbidden only on the null-supplying side.
      // Keep this separate from the stricter recursive member rules used by
      // other engines. A window aggregate isn't a grouping aggregate here.
      const auto nullable = detail::nullableJoinInputs(member, [&] { checkStop(c); });
      bool seen = false;
      for (std::size_t i = 0; i < member.tables.size(); ++i) {
        const auto &input = member.tables[i];
        if (input.workingTableOf != owner) continue;
        if (seen)
          c.report(DiagnosticCode::UnsupportedSyntax, input.sourceNameOrigin,
                   "recursive term can reference the working table only once directly");
        if (nullable[i])
          c.report(DiagnosticCode::UnsupportedSyntax, input.sourceNameOrigin,
                   "recursive working table cannot appear on the nullable side of an outer join");
        seen = true;
      }
      if (features->aggregate)
        c.report(DiagnosticCode::UnsupportedSyntax, member.origin,
                 "PostgreSQL recursive term cannot aggregate over the working table");
      if (!syntax.orderBy.empty() || syntax.limitSyntax != LimitSyntax::None || !syntax.rowLocks.empty())
        c.report(DiagnosticCode::UnsupportedSyntax, syntax.origin,
                 "递归 UNION 顶层不能指定 ORDER BY、分页或行锁，请将它们移到外层查询");
      return true;
    }
    const bool outerJoin = std::any_of(member.relations.begin(), member.relations.end(),
        [](const auto &r) { return r.join == JoinKind::Left || r.join == JoinKind::Right ||
                                   r.join == JoinKind::Full; });
    const auto recursiveLimit = featureStatus(c.dialect, c.options, SqlFeature::BoundedRecursiveUnion);
    const bool cappedUnion = syntax.limit || syntax.offset;
    if (references != 1 || member.distinct || member.having ||
        !member.groupBy.empty() || member.groupByAll || features->aggregate || features->window ||
        outerJoin || !member.orderBy.empty() || member.limit || member.offset ||
        !syntax.orderBy.empty() || (cappedUnion && recursiveLimit == FeatureStatus::Unavailable))
      c.report(DiagnosticCode::UnsupportedSyntax, member.origin,
               "recursive member requires one direct work-table input and no aggregation, window, outer join, ordering or member pagination");
    if (cappedUnion && recursiveLimit == FeatureStatus::RequiresNewerVersion)
      c.report(DiagnosticCode::UnsupportedVersion, syntax.origin, "recursive CTE LIMIT requires MySQL 8.0.19 or later");
    return true;
  }

auto Lowering::bindOracleCollectionSubscript(const ModelSelect &query, ModelExpression &call, bool procedural) -> bool {
    if (!dialectSemanticTraits(activeProfile()).supportsOracleCompatCollections)
      return false;
    if (!procedural && names.environment == SemanticEnvironment::Sql &&
        builtinOperator(c.dialect, call.name, call.nameQuoted, call.argumentCount()))
      return false;
    const auto *source = localBinding(call.name);
    auto collection = source ? source->oracleCollection : nullptr;
    if (!collection && !source && call.name.size() > 1) {
      for (auto size = std::min<std::size_t>(2, call.name.size() - 1); size > 0; --size) {
        const auto first = call.name.begin() + size;
        source = localBinding(std::vector<std::string>(call.name.begin(), first), true);
        if (!source) continue;
        const auto field = findProceduralRecordField(source->recordDefinition, first, call.name.end());
        if (field.column && field.column->oracleCollection) {
          collection = field.column->oracleCollection;
          call.extraMut().localRecordMember = true;
          call.extraMut().localRecordMembers = static_cast<std::uint8_t>(call.name.size() - size);
        }
        break;
      }
    }
    if (!source || !source->symbol || !collection) return false;
    if (call.operands.size() != 1 || query.expressions.at(call.operands.front()).kind == ExprKind::NamedArgument) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin, "a collection subscript requires one positional index");
      return true;
    }
    call.localSymbol = source->symbol;
    call.oracleMut().collectionSubscript = true;
    call.extraMut().routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
    call.oracleMut().subscriptReceiver = std::move(collection);
    call.oracleMut().collectionValue = call.oracleOrEmpty().subscriptReceiver->elementCollection;
    call.type = valueCategory(*call.extraOrEmpty().routineType);
    return true;
  }

void Lowering::bindOracleCollectionAccess(ModelSelect &query, ModelExpression &value) {
    const auto &receiver = query.expressions.at(value.operands.front());
    if (!receiver.localSymbol && !receiver.oracleOrEmpty().collectionValue && !receiver.oracleOrEmpty().subscriptReceiver) {
      c.report(DiagnosticCode::UnsupportedSyntax, value.origin,
               "PL/SQL collection access requires a bound local collection");
      return;
    }
    value.localSymbol = receiver.localSymbol;
    ProceduralRecordField receiverField;
    if (receiver.kind == ExprKind::OracleRecordField)
      receiverField = findProceduralRecordField(receiver.extraOrEmpty().localRecord, receiver.name.begin(), receiver.name.end());
    if (value.kind == ExprKind::OracleNestedCollectionElement) {
      auto collection = receiver.oracleOrEmpty().collectionValue;
      if (!collection) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the indexed PL/SQL value is not a collection");
        return;
      }
      value.oracleMut().collectionSubscript = true;
      value.extraMut().routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
      value.oracleMut().subscriptReceiver = std::move(collection);
      value.oracleMut().collectionValue = value.oracleOrEmpty().subscriptReceiver->elementCollection;
    } else {
      value.extraMut().localRecord = receiver.oracleOrEmpty().subscriptReceiver ? receiver.oracleOrEmpty().subscriptReceiver->elementRecord
                                                            : receiverField.nested;
      if (!value.extraOrEmpty().localRecord && receiver.extraOrEmpty().routineType &&
          (receiver.extraOrEmpty().routineType->family != TypeFamily::Unknown ||
           (receiver.oracleOrEmpty().subscriptReceiver && receiver.oracleOrEmpty().subscriptReceiver->elementCollection))) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the PL/SQL value is not a record");
        return;
      }
      const auto field = findProceduralRecordField(value.extraOrEmpty().localRecord, value.name.begin(), value.name.end());
      if (field.missing) {
        c.report(DiagnosticCode::UnknownColumn, value.origin, "field not found in PL/SQL record: " + value.name.front());
        return;
      }
      if (field.column) {
        value.extraMut().routineType = field.column->sqlType;
        value.oracleMut().collectionValue = field.column->oracleCollection;
      }
    }
    if (value.extraOrEmpty().routineType) value.type = valueCategory(*value.extraOrEmpty().routineType);
  }

void Lowering::bindOracleExceptionStatus(const ModelSelect &query, ModelExpression &expression) {
    const bool mariaOra = activeProfile().extension == SqlExtension::MariaDbOracle;
    if ((!dialectSemanticTraits(activeProfile()).isNativeOracle && activeProfile().extension != SqlExtension::Dameng && !mariaOra) || (!mariaOra && names.environment == SemanticEnvironment::Sql) || expression.localSymbol || (expression.kind != ExprKind::Name && expression.kind != ExprKind::Call)) return;
    const auto builtin = oracleExceptionStatusName(expression.name);
    if (builtin.empty() || std::any_of(names.routines.begin(), names.routines.end(), [&](const auto &routine) {
          return oracleLocalRoutineMatches(routine, expression.name);
        }))
      return;
    const bool code = builtin == "SQLCODE";
    expression.kind = ExprKind::OracleExceptionStatus;
    expression.value = builtin;
    expression.type = code ? ValueType::Integer : ValueType::String;
    expression.routineVolatility = FunctionVolatility::Volatile;
    if (expression.operands.size() > (code ? 0u : 1u))
      c.report(DiagnosticCode::RoutineArgumentCount, expression.origin,
               code ? "SQLCODE takes no arguments" : "SQLERRM takes at most one error code");
    else if (!expression.operands.empty() &&
             query.expressions.at(expression.operands.front()).kind == ExprKind::NamedArgument)
      c.report(DiagnosticCode::RoutineArgumentName, expression.origin, "SQLERRM requires a positional error code");
  }

auto Lowering::validOracleCollectionMethod(const ModelSelect &query, const ExternalSymbol &receiver,
                                   const OracleCollectionMethodSpec &method, const std::vector<ExprId> &arguments,
                                   bool procedure, SourceRange origin) -> bool {
    const auto report = [&](DiagnosticCode code, std::string message) {
      c.report(code, origin, std::move(message));
      return false;
    };
    if (query.context.environment == SemanticEnvironment::Sql)
      return report(DiagnosticCode::InvalidQueryShape, "Oracle collection methods can only be used in PL/SQL");
    if (method.procedure() != procedure)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) +
          (procedure ? " returns a value and cannot be invoked as a procedure" : " must be invoked as a procedure"));
    if (procedure && !receiver.writable)
      return report(DiagnosticCode::InvalidQueryShape, "a collection procedure cannot modify a read-only receiver");
    const auto maximum = method.maxArguments(receiver.oracleCollection->kind);
    if (!maximum)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) + " is unavailable for this collection type");
    if (arguments.size() < method.minimum || arguments.size() > *maximum)
      return report(DiagnosticCode::RoutineArgumentCount, "wrong number of arguments for " + std::string(method.name));
    for (const auto argument : arguments)
      if (query.expressions.at(argument).kind == ExprKind::NamedArgument)
        return report(DiagnosticCode::RoutineArgumentName, "Oracle collection methods require positional arguments");
    return true;
  }

auto Lowering::bindOracleCollectionMethod(const ModelSelect &query, ModelExpression &access,
                                  const Visible &visible, const Frames &outer) -> bool {
    if (access.localSymbol) return false;
    std::vector<std::string> receiver;
    const auto *local = oracleCollectionReceiver(access.name, receiver);
    if (!local) return false;
    if (query.context.environment == SemanticEnvironment::Sql) {
      const auto aliasVisible = [&](const ModelSelect &owner, const Visible &tables) {
        return std::any_of(tables.begin(), tables.end(), [&](auto table) { return matchesTable(owner, table, receiver); });
      };
      if (aliasVisible(query, visible) || std::any_of(outer.begin(), outer.end(), [&](const auto &scope) {
            return aliasVisible(*scope.query, scope.visible);
          })) return false;
    }
    const bool foldMethod = dialectSemanticTraits(activeProfile()).supportsOpenGaussOracleCompat && (access.nameQuoted.empty() || !access.nameQuoted.back());
    const auto *method = oracleCollectionMethodSpec(foldMethod ? asciiUpper(access.name.back()) : access.name.back());
    if (!method) {
      if (query.context.environment == SemanticEnvironment::Sql) return false;
      c.report(DiagnosticCode::UnknownRoutine, access.origin, "unknown Oracle collection method: " + access.name.back());
      return true;
    }
    if (!validOracleCollectionMethod(query, *local, *method, access.operands, false, access.origin)) return true;
    SqlType result;
    using Result = OracleCollectionMethodSpec::Result;
    if (method->result == Result::Index) {
      result = local->oracleCollection->index;
      result.nullability = Nullability::Nullable;
    } else if (method->result == Result::Boolean) {
      result = categoryType(ValueType::Boolean, Nullability::NotNull);
    } else {
      result.family = TypeFamily::Integer;
      result.bits = 32;
      result.nullability = method->method == OracleCollectionMethod::Count ||
              local->oracleCollection->kind == OracleCollectionKind::Varray
          ? Nullability::NotNull : Nullability::Nullable;
    }
    access.localSymbol = local->symbol;
    access.oracleMut().collectionMethod = method->method;
    access.routineResolved = true;
    access.routineKind = RoutineKind::Scalar;
    access.type = valueCategory(result);
    access.extraMut().routineType = std::make_shared<const SqlType>(std::move(result));
    return true;
  }

auto Lowering::lowerDuckDbMacroBody(const BasicDuckDbMacro<std::string, std::vector<std::string>> &macro,
                              const ModelStatement &body, const Ctes &ctes, const Frames &outer) -> QueryId {
    struct RestoreLocalScope {
      NameResolutionContext &names;
      std::vector<ExternalSymbol> locals;
      std::shared_ptr<const LocalBindingScope> scope;
      std::optional<LocalBindingIndex> &index;
      std::optional<LocalBindingIndex> enclosingIndex;
      LocalNamePolicy policy;
      ~RestoreLocalScope() {
        names.locals = std::move(locals);
        names.localScope = std::move(scope);
        index = std::move(enclosingIndex);
        names.localPolicy = policy;
      }
    } restore{names, std::move(names.locals), std::move(names.localScope),
              localBindings, std::move(localBindings), names.localPolicy};
    localBindings.reset();
    names.localPolicy = LocalNamePolicy::PreferLocals;
    for (const auto &parameter : macro.parameters) {
      ExternalSymbol symbol;
      symbol.name = {parameter.name};
      symbol.symbol = static_cast<std::uint32_t>(names.locals.size() + 1);
      if (parameter.type) {
        const auto type = resolveDeclaredType(*parameter.type, activeProfile(), TypeUse::Signature);
        if (!type.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, parameter.type->origin, type.error);
        symbol.type = valueCategory(type.type);
        symbol.sqlType = std::make_shared<const SqlType>(type.type);
      }
      names.locals.push_back(std::move(symbol));
    }
    const auto id = run(body, ctes, outer, nullptr);
    const auto &query = c.model.queries.at(id - 1);
    if (!macro.table && query.tables.empty())
      for (const auto &expression : query.expressions)
        if (expression.kind == ExprKind::Name && !expression.name.empty() && !expression.localSymbol &&
            !expression.duckDbOrEmpty().lambdaSymbol && !expression.binding)
          c.report(DiagnosticCode::UnknownColumn, expression.origin,
                   "unknown DuckDB macro parameter: " + expression.name.front());
    return id;
  }

void Lowering::lowerPostgresSchemaElements(const ModelPgNamespace &syntax, ModelDdl &ddl) {
    auto ns = std::make_shared<ModelPgNamespace>(*ddl.postgresNamespace); ns->elements.clear();
    struct RestoreScope {
      const CatalogSnapshot *&catalog;
      const CatalogSnapshot *parent;
      NameResolutionContext &names;
      NameResolutionContext enclosing;
      ~RestoreScope() { catalog = parent; names = std::move(enclosing); }
    } restore{catalog, catalog, names, names};
    if (!ddl.name.empty()) {
      const auto path = names.postgresSearchPath;
      auto elements = std::make_shared<std::vector<PgSearchPathEntry>>();
      names.schema = ddl.name.front();
      elements->push_back({names.schema});
      if (path) {
        for (const auto &entry : *path)
          if (entry.name != names.schema) elements->push_back(entry);
      } else if (!restore.enclosing.schema.empty() && restore.enclosing.schema != names.schema) {
        elements->push_back({restore.enclosing.schema});
      }
      names.postgresSearchPath = std::move(elements);
      names.postgresSearchPathUnknown = false;
    } else {
      names.schema.clear();
      names.postgresSearchPath.reset();
      names.postgresSearchPathUnknown = true;
    }
    ScriptContext scoped(c.dialect, ddl.name.empty() ? nullptr : catalog, names);
    catalog = &scoped;

    // Released versions through PostgreSQL 19 run each class in order when
    // deploying a compound schema definition, preserving order within a class.
    std::array<std::vector<QueryId>, 6> batches;
    for (const auto id : syntax.elements) {
      const auto &element = parsed.query(id);
      std::size_t phase = 5;
      if (element.trigger) phase = 4;
      else if (element.ddl) {
        switch (element.ddl->object) {
        case ObjectKind::Sequence: phase = 0; break;
        case ObjectKind::Table: phase = 1; break;
        case ObjectKind::View: phase = 2; break;
        case ObjectKind::Index: phase = 3; break;
        default: break;
        }
      }
      batches[phase].push_back(id);
    }
    for (const auto &batch : batches)
      for (const auto id : batch) {
        checkStop(c);
        const auto before = c.diagnostics.size();
        const auto model = run(parsed.query(id));
        ns->elements.push_back(model);
        if (c.diagnostics.size() == before)
          if (const auto error = scoped.observe(c.model, model)) {
            c.report(error->code, error->range, error->message);
            if (error->code == DiagnosticCode::ResourceLimit) throw CompilationAborted{};
          }
      }
    ddl.postgresNamespace = std::move(ns);
  }

} // namespace quesail::sql::compiler::model_detail
