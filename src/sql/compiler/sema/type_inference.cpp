#include "type_inference_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
namespace quesail::sql::compiler {
namespace type_inference_detail {

SqlType TypeInferenceEngine::expression(QueryId query,ExprId id,std::size_t depth) {
    tick(depth);
    if(!query || query>c.model.queries.size() || !id || id>=c.model.queries[query-1].expressions.size())return {};
    if(query - 1 < startQuery_) return c.model.types.get(c.model.queries[query-1].expressions[id].sqlType);
    auto &state=states[query-1][id];auto &q=c.model.queries[query-1];auto &e=q.expressions[id];
    if(state==2)return c.model.types.get(e.sqlType);
    if(state==1)return {}; // Unknown facts for malformed/recursive alias dependencies.
    state=1;
    std::vector<SqlType> operands;for(auto child:e.operands)operands.push_back(expression(query,child,depth+1));
    auto type=categoryType(e.type);
    auto child=[&](std::size_t index){return index<operands.size()?operands[index]:SqlType{};};
    if(e.outputColumn && *e.outputColumn<q.projections.size() && q.projections[*e.outputColumn].expression!=id) {
      const auto &projection = q.projections[*e.outputColumn];
      type = e.extraOrEmpty().expandedOutputField ? projectedComposite(q, projection, e.extraOrEmpty().expandedOutputField - 1, depth)
                                   : expression(query, projection.expression, depth + 1);
    }
    else if (e.clickHouseOrEmpty().scalar.scope) {
      type = expression(e.clickHouseOrEmpty().scalar.scope, e.clickHouseOrEmpty().scalar.expression, depth + 1);
      e.type = valueCategory(type);
    }
    else if (e.dialectOrEmpty().couchbaseName && e.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Variable &&
             e.name.size() == 1) {
      const auto &binding = *e.dialectOrEmpty().couchbaseName;
      const auto &declaration = c.model.queries.at(binding.scope - 1).ext().couchbaseBindings.at(binding.index);
      if (declaration.kind == CouchbaseBindingKind::GroupRows) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
      } else if (declaration.kind != CouchbaseBindingKind::IterationItem &&
                 declaration.kind != CouchbaseBindingKind::IterationPosition) {
        type = expression(binding.scope, declaration.value, depth + 1);
      }
    }
    else if (e.oracleOrEmpty().subscriptReceiver || e.kind == ExprKind::OracleRecordField) {
      if (e.extraOrEmpty().routineType) type = *e.extraOrEmpty().routineType;
    }
    else if (e.extraOrEmpty().localRecordMember) {
      if (e.kind != ExprKind::Star && e.extraOrEmpty().localRecord)
        for (const auto &column : e.extraOrEmpty().localRecord->columns)
          if (column.name == e.name.back() && column.sqlType) {
            type = *column.sqlType;
            type.nullability = Nullability::Unknown;
            break;
          }
      if (dialectTypeTraits(c.dialect).hasMariaDbTypeSystem && q.context.mySqlTriggerRows && e.localSymbol) {
        const auto &rows = *q.context.mySqlTriggerRows;
        if ((e.localSymbol == rows.oldSymbol && (rows.events & triggerEventBit(TriggerEvent::Insert))) ||
            (e.localSymbol == rows.newSymbol && (rows.events & triggerEventBit(TriggerEvent::Delete))))
          type.nullability = Nullability::Nullable;
      }
    }
    else if (e.oracleOrEmpty().iteratorSymbol) {
      if (const auto entry = oracleIteratorTypes.find(e.oracleOrEmpty().iteratorSymbol); entry != oracleIteratorTypes.end()) {
        const auto &source = entry->second;
        auto record = source.declaredRecord;
        if (source.expression) {
          expression(source.query, source.expression, depth + 1);
          const auto &iterationSource = c.model.queries.at(source.query - 1).expressions.at(source.expression);
          if (isOracleIteratorQuerySource(iterationSource)) {
            if (source.index) type = oracleCollectionIntegerIndex();
            else if (!record && !source.declared) record = iterationSource.oracleOrEmpty().iteratorRow;
          } else if (const auto &collection = iterationSource.oracleOrEmpty().collectionValue) {
            type = source.index ? collection->index : collection->element;
            if (!source.index) {
              if (!record) record = collection->elementRecord;
              e.oracleMut().collectionValue = collection->elementCollection;
            }
          }
        } else {
          type = oracleCollectionIntegerIndex();
        }
        if (source.declared) type = *source.declared;
        e.oracleMut().iteratorRow = record;
        if (e.name.size() > 1) {
          const auto field = findProceduralRecordField(record, std::next(e.name.begin()), e.name.end());
          e.oracleMut().collectionValue = field.column ? field.column->oracleCollection : nullptr;
          if (field.missing)
            c.report(DiagnosticCode::UnknownColumn, e.origin,
                     "field not found in Oracle iterator record: " + e.name.back());
          else if (!record && type.family != TypeFamily::Unknown)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "the Oracle iterand does not have record fields");
          e.oracleMut().iteratorRow = field.nested;
          type = field.column ? (field.column->sqlType ? *field.column->sqlType : categoryType(field.column->type)) : SqlType{};
        }
      }
    }
    else if (e.duckDbOrEmpty().lambdaSymbol) {
      const auto binding = lambdaTypes.find(e.duckDbOrEmpty().lambdaSymbol);
      if (binding != lambdaTypes.end()) {
        const auto &source = binding->second;
        if (source.index) {
          type.family = TypeFamily::Integer;
          type.bits = 64;
          type.nullability = Nullability::NotNull;
        } else if (source.columnName) {
          type = categoryType(ValueType::String, Nullability::NotNull);
        } else {
          type = expression(source.query, source.list, depth + 1);
          if (type.arrayDimensions) --type.arrayDimensions;
          else type = {};
          if (source.seed) type = common({type, expression(source.query, source.seed, depth + 1)});
          type.nullability = Nullability::Unknown;
        }
        if (e.name.size() > 1 && !(e.clickHouseOrEmpty().tupleColumnParts && type.structured)) {
          if (type.opaqueName.empty() &&
              (source.columnName || type.family == TypeFamily::Integer || type.family == TypeFamily::Floating ||
               type.family == TypeFamily::Decimal || type.family == TypeFamily::Boolean))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     c.options.extension == SqlExtension::ClickHouse
                         ? "ClickHouse cannot extract a field from this lambda parameter type"
                         : "DuckDB cannot extract a field from this lambda parameter type");
          type = {};
        }
      }
    }
    else if (c.options.extension == SqlExtension::DuckDb && e.localSymbol &&
             e.localSymbol <= q.context.localSymbols().size()) {
      const auto &local = q.context.localSymbols()[e.localSymbol - 1];
      if (local.symbol == e.localSymbol && local.sqlType) type = *local.sqlType;
    }
    else if (e.oracleOrEmpty().collectionMethod && e.extraOrEmpty().routineType) type = *e.extraOrEmpty().routineType;
    else if (const auto *local = localType(e.localSymbol)) type = *local;
    else if (e.binding) {
      type = binding(*e.binding, depth + 1);
      if (e.dialectOrEmpty().redshiftSuperColumnParts) {
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Redshift path navigation requires a SUPER column");
        type.nullability = Nullability::Nullable;
      }
    }
    else if (e.kind == ExprKind::Name && (e.value == "ORACLE_RETURNING_ROWID" || e.value == "ORACLE_ROWID"))
      type.opaqueName = {"ROWID"};
    else if (e.kind == ExprKind::Name && e.value == "ORACLE_ROWNUM") {
      type.family = TypeFamily::Integer;
      type.nullability = Nullability::NotNull;
    }
    else if(e.oracleOrEmpty().versionColumn)type=oracleVersionColumnType(e.name.back()).value_or(SqlType{});
    else if(e.extraOrEmpty().rowBinding && e.kind != ExprKind::Db2iRelativeRecordNumber && e.kind != ExprKind::Db2OrderOf) {
      const auto &row = *e.extraOrEmpty().rowBinding;
      const auto &owner = c.model.queries.at(row.scope - 1);
      const auto &table = owner.tables.at(row.table);
      if (const auto &unnest = table.googleSqlUnnest) {
        type = googleSqlUnnestElement(owner, *unnest, depth);
      } else if (table.query && c.model.queries.at(table.query - 1).ext().googleSqlValueTable) {
        type = googleSqlValueType(c.model.queries.at(table.query - 1), depth + 1);
        if (nullableTables.at(row.scope - 1).at(row.table)) type.nullability = Nullability::Nullable;
      } else {
        type = {};
        type.opaqueName = owner.target ? owner.target->name : std::vector<std::string>{"record"};
        type.nullability = nullableTables.at(row.scope - 1).at(row.table) ? Nullability::Nullable : Nullability::NotNull;
      }
    }
    else if(!e.extraOrEmpty().coalescedBindings.empty()) {
      std::vector<SqlType> columns;for(const auto &column:e.extraOrEmpty().coalescedBindings)columns.push_back(binding(column,depth+1));
      type=common(columns);type.nullability=Nullability::Unknown;
    } else switch(e.kind) {
    case ExprKind::Null:
      type = q.ext().h2ActiveMode == SqlExtension::H2Oracle
          ? categoryType(ValueType::Null, Nullability::Nullable) : categoryType(ValueType::Null);
      break;
    case ExprKind::MariaDbTriggerPredicate:
      type = categoryType(ValueType::Boolean, Nullability::NotNull);
      break;
    case ExprKind::OracleRecordField:
    case ExprKind::OracleNestedCollectionElement:
    case ExprKind::Error:
      break;
    case ExprKind::OracleReturningColumn:
      type = child(0);
      if (q.kind == StatementKind::Merge || q.kind == StatementKind::Select ||
          (q.kind == StatementKind::Insert && e.value == "OLD") ||
          (q.kind == StatementKind::Delete && e.value == "NEW"))
        type.nullability = Nullability::Nullable;
      break;
    case ExprKind::OracleCursorAttribute:
    case ExprKind::OracleExceptionStatus: {
      type = categoryType(e.type);
      if (e.operands.empty()) break;
      const auto arg = child(0);
      if (arg.arrayDimensions || arg.structured || arg.family == TypeFamily::Boolean ||
          arg.family == TypeFamily::Bytes || arg.family == TypeFamily::Binary || arg.family == TypeFamily::VarBinary ||
          arg.family == TypeFamily::Date || arg.family == TypeFamily::Time || arg.family == TypeFamily::Timestamp ||
          arg.family == TypeFamily::Interval)
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                 e.kind == ExprKind::OracleCursorAttribute ? "bulk cursor attribute index must be numeric" :
                                                            "SQLERRM error code must be numeric");
      break;
    }
    case ExprKind::Db2iRelativeRecordNumber:
      type.family = TypeFamily::Decimal;
      type.precision = 15;
      type.scale = 0;
      type.nullability = Nullability::Nullable;
      break;
    case ExprKind::Db2OrderOf:
    case ExprKind::DatePart:
      // Grammar keywords have no SQL value and never carry NULL.
      type = {};
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::SqlServerPartitionValue:
      type.family = TypeFamily::Integer;
      type.bits = 32;
      type.unsignedInteger = false;
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::VitessSequenceValue:
      type.family = TypeFamily::Integer;
      type.bits = 64;
      type.unsignedInteger = false;
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::HierarchyValue:
      if (q.context.edbCompatibility) {
        type.family = TypeFamily::Integer;
        type.bits = 32;
        type.unsignedInteger = false;
        type.nullability = Nullability::NotNull;
        break;
      }
      [[fallthrough]];
    case ExprKind::OracleSequenceValue:
      type.family=TypeFamily::Decimal; // Oracle NUMBER without declared precision or scale.
      type.nullability=Nullability::NotNull;
      break;
    case ExprKind::OracleRemoteCall:
      // The caller's catalog has no authoritative return type for a remote routine.
      type = {};
      break;
    case ExprKind::SequenceValue:
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength) {
        type = c.model.types.get(e.sqlType);
        type.nullability = Nullability::NotNull;
        e.type = valueCategory(type);
      } else if (dialectTypeTraits(c.dialect).hasCubridCollections) {
        type.family = TypeFamily::Decimal;
        type.precision = 38;
        type.scale = 0;
        type.nullability = Nullability::NotNull;
        e.type = ValueType::Decimal;
      } else {
        type = mariaDbSequenceResultType(c.options, c.model.types.get(e.sqlType).unsignedInteger);
        e.type = ValueType::Integer;
      }
      e.routineVolatility = FunctionVolatility::Volatile;
      break;
    case ExprKind::PostgresMultiUnnest:
      for (std::size_t index = 0; index < operands.size(); ++index)
        if (!operands[index].arrayDimensions && operands[index].opaqueName.empty() &&
            operands[index].family != TypeFamily::Unknown)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                   "multiple-array UNNEST requires each argument to be an array of known type");
      break;
    case ExprKind::PostgresSubstring: {
      const auto source = child(0);
      const auto category = knownPgCategory(source);
      const bool bytes = category == PgTypeCategory::Bytes;
      const bool text = category == PgTypeCategory::Text;
      if ((category && !text && !bytes) || source.arrayDimensions)
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                 "PostgreSQL SUBSTRING requires a string or byte string input");
      const auto canBePosition = [](const SqlType &arg) {
        return !arg.arrayDimensions && (pgUntyped(arg) || pgTypeIsUnresolved(arg) ||
            !arg.opaqueName.empty() || (arg.family == TypeFamily::Integer && (!arg.bits || *arg.bits <= 32)));
      };
      const auto begin = std::next(operands.begin());
      const bool positional = e.value != "SIMILAR" && std::all_of(begin, operands.end(), canBePosition);
      const bool pattern = e.value != "FOR" && !bytes && std::none_of(begin, operands.end(), pgKnownNonText);
      if (!positional && !pattern)
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 "PostgreSQL SUBSTRING requires 32-bit positions or a text pattern and escape");
      if (bytes) type = source;
      else if (text || pattern || pgUntyped(source)) {
        type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Postgres), "text").value_or(SqlType{});
        type.collation = source.collation;
      }
      type.nullability = pattern ? Nullability::Nullable : combined(operands);
      break;
    }
    case ExprKind::SqlTrim: {
      const auto &source = operands.front();
      const bool duck = c.options.extension == SqlExtension::DuckDb;
      const bool openGauss = c.options.extension == SqlExtension::OpenGauss;
      const auto &trimSpec = dialectSpecFor({c.dialect, c.options.extension});
      const bool postgresOperands = trimSpec.isFamily(DialectFamily::Postgres) &&
          (!openGauss || c.options.openGaussMode == OpenGaussMode::PostgreSql);
      const auto byteDomain = std::find_if(operands.begin(), operands.end(), [](const auto &operand) {
        return knownPgCategory(operand) == PgTypeCategory::Bytes;
      });
      const bool bytes = postgresOperands && !duck && byteDomain != operands.end();
      if (postgresOperands || trimSpec.isFamily(DialectFamily::SqlServer))
        for (std::size_t index = 0; index < operands.size(); ++index) {
          const auto &operand = operands[index];
          const auto category = knownPgCategory(operand);
          if (operand.arrayDimensions || pgJsonType(operand) || (category && category !=
              (bytes ? PgTypeCategory::Bytes : PgTypeCategory::Text)))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                     bytes ? "TRIM byte-string operands must both use BYTEA" : "TRIM requires text operands");
        }
      if (bytes && operands.size() == 1)
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "PostgreSQL BYTEA TRIM requires explicit trim bytes");
      if (trimSpec.isFamily(DialectFamily::SqlServer) && operands.size() == 2) {
        const auto &flavor = operands.back().flavor;
        if (flavor == "max" || flavor == "TEXT" || flavor == "NTEXT")
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.back()).origin,
                   "SQL Server TRIM characters require a non-LOB character type");
      }
      if (trimSpec.isFamily(DialectFamily::Oracle) && e.operands.size() == 2) {
        const auto &characters = q.expressions.at(e.operands.back());
        if (characters.kind == ExprKind::String &&
            std::count_if(characters.value.begin(), characters.value.end(),
                [](unsigned char ch) { return (ch & 0xc0) != 0x80; }) > 1)
          c.report(DiagnosticCode::InvalidQueryShape, characters.origin,
                   "Oracle TRIM accepts one trim character");
      }
      if (bytes) type = *byteDomain;
      else if (trimSpec.isFamily(DialectFamily::Postgres) && !duck) {
        static const auto text = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Postgres), "text").value_or(SqlType{});
        type = text;
        type.collation = source.collation;
      } else if (trimSpec.isFamily(DialectFamily::SqlServer) && knownPgCategory(source) == PgTypeCategory::Text) {
        type = source;
        if (type.family == TypeFamily::Character) type.family = TypeFamily::VarCharacter;
      } else {
        type = categoryType(valueCategory(source) == ValueType::Binary ? ValueType::Binary : ValueType::String);
      }
      type.nullability = (trimSpec.supportsNullableEmptyString ||
          (openGauss && (!c.options.openGaussMode || c.options.openGaussMode == OpenGaussMode::Oracle)))
          ? Nullability::Nullable : combined(operands);
      break;
    }
    case ExprKind::Db2SpecialRegister: {
      const auto *reg = db2SpecialRegister(e.value);
      if (!reg) break;
      type.family = reg->type;
      if (reg->type == TypeFamily::Integer) {
        type.bits = reg->size;
        type.unsignedInteger = false;
      } else if (reg->type == TypeFamily::Timestamp) {
        type.precision = e.operands.empty() ? reg->size : parseStrictInt(q.expressions.at(e.operands.front()).value).value_or(reg->size);
        type.timeZone = TimeZoneKind::Without;
      } else if (reg->type == TypeFamily::Time) {
        type.precision = 0;
        type.timeZone = TimeZoneKind::Without;
      } else if (reg->size) {
        type.length = reg->size;
      }
      type.nullability = Nullability::NotNull;
      break;
    }
    case ExprKind::MergeAction: {
      static const auto actionType=catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::SqlServer),"nvarchar(10)").value_or(SqlType{});
      type=dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) ? catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Postgres),"text").value_or(SqlType{}) : actionType;
      type.nullability=Nullability::NotNull;
      break;
    }
    case ExprKind::String: {
      if (e.dialectOrEmpty().firebirdLiteralCharset) {
        type = firebirdEncodedLiteral(e);
        e.type = valueCategory(type);
        break;
      }
      if (c.options.extension == SqlExtension::OpenGauss && e.value.empty() &&
          c.options.openGaussMode == OpenGaussMode::Oracle) {
        type = categoryType(ValueType::Null, Nullability::Nullable);
        break;
      }
      if (c.options.extension == SqlExtension::Dameng && e.value.empty()) {
        // COMPATIBLE_MODE determines whether the empty string is NULL.
        // A dialect profile alone does not establish the server setting.
        type = categoryType(ValueType::String, Nullability::Unknown);
        break;
      }
      const auto &strSpec = dialectSpecFor({c.dialect, c.options.extension});
      type=categoryType(strSpec.emptyStringIsNull && e.value.empty()?ValueType::Null:ValueType::String,Nullability::NotNull);
      type.flavor=strSpec.supportsUntypedStringLiteral?"untyped-string-literal":"connection-string-literal";
      if (const auto charset = mySqlLiteralCharset(e); !charset.empty()) {
        type.characterSet = {charset};
        type.flavor = "mysql-introduced-string-literal";
        if (charset == "binary") {
          type.family = TypeFamily::VarBinary;
          type.length = e.value.size();
          type.lengthUnit = LengthUnit::Bytes;
        }
      } else if (strSpec.supportsUntypedStringLiteral) {
        type.family = TypeFamily::Unknown;
        if (c.options.extension == SqlExtension::OpenGauss && e.value.empty() && !c.options.openGaussMode)
          type.nullability = Nullability::Unknown;
      }
      else if (strSpec.isFamily(DialectFamily::SqlServer)) {
        type.family = TypeFamily::VarCharacter;
        type.nationalCharacter = e.extraOrEmpty().unicodeString;
        type.lengthUnit = e.extraOrEmpty().unicodeString ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
        if (e.extraOrEmpty().unicodeString) {
          std::size_t units = 0;
          for (const unsigned char byte : e.value)
            if ((byte & 0xc0) != 0x80) units += byte < 0xf0 ? 1 : 2;
          if (units > 4000) type.flavor = "max";
          else type.length = std::max<std::size_t>(1, units);
        } else if (std::all_of(e.value.begin(), e.value.end(), [](unsigned char byte) { return byte < 0x80; })) {
          if (e.value.size() > 8000) type.flavor = "max";
          else type.length = std::max<std::size_t>(1, e.value.size());
        }
      }
      else if (dialectTypeTraits(c.dialect).usesUtf16CharLength) {
        type.family = TypeFamily::VarCharacter;
        type.lengthUnit = LengthUnit::Utf16CodeUnits;
        type.length = 0;
        for (const unsigned char byte : e.value)
          if ((byte & 0xc0) != 0x80) *type.length += byte < 0xf0 ? 1 : 2;
      }
      if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && type.family == TypeFamily::String) {
        // Connection encoding may differ from the UTF-8 editor buffer. Count
        // only known UTF-8 or plain ASCII here. Binary literals use bytes.
        const bool utf8 = !type.characterSet.empty() && type.characterSet.front() == "utf8mb4";
        if (utf8 || (type.characterSet.empty() &&
            std::all_of(e.value.begin(), e.value.end(), [](unsigned char b) { return b < 128; }))) {
          type.lengthUnit = LengthUnit::Characters;
          type.length = std::count_if(e.value.begin(), e.value.end(),
              [](unsigned char b) { return (b & 0xc0) != 0x80; });
        }
      }
      break;
    }
    case ExprKind::Parameter:
      if (e.clickHouseOrEmpty().substitution) {
        type = lowerClickHouseType(e.clickHouseOrEmpty().substitution->type, depth + 1, [&](std::size_t level) {
          tick(level);
          if (detail::lowCompilerStack()) limit("ClickHouse parameter type nesting limit exceeded");
        });
        e.type = valueCategory(type);
        const bool pagination = id == q.limit || id == q.offset ||
            (q.limitBy && (id == q.limitBy->count || id == q.limitBy->offset));
        if (pagination && (type.structured || type.arrayDimensions ||
            (type.family != TypeFamily::Unknown && type.family != TypeFamily::Integer)))
          c.report(DiagnosticCode::InvalidQueryShape, e.clickHouseOrEmpty().substitution->type.origin,
                   "ClickHouse LIMIT and OFFSET require integer parameters");
        break;
      }
      if (q.ext().vitessSequence && q.ext().vitessSequence->count == id) {
        type.family = TypeFamily::Integer;
        type.bits = 64;
        type.unsignedInteger = false;
        type.nullability = Nullability::NotNull;
      }
      if ((dialectTypeTraits(c.dialect).preservesTypedLiteralSqlType || dialectTypeTraits(DialectProfile{c.dialect, c.options.extension}).isTimesTenFamily) && e.sqlType)
        type = c.model.types.get(e.sqlType);
      if (dialectTypeTraits(c.dialect).sqliteAffinityTyping && q.ext().sqliteMaintenance && q.ext().sqliteMaintenance->filename == id)
        type = categoryType(ValueType::String);
      if (e.sqlServerOrEmpty().scalar && q.context.sqlServerScalars &&
          *e.sqlServerOrEmpty().scalar < q.context.sqlServerScalars->size()) {
        const auto &binding = (*q.context.sqlServerScalars)[*e.sqlServerOrEmpty().scalar];
        if (binding.type) {
          type = *binding.type;
          if (type.nullability == Nullability::Unknown) type.nullability = Nullability::Nullable;
          e.type = valueCategory(type);
        }
      }
      if (!e.localSymbol && dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && !e.value.empty() && e.value.front() == '$') {
        const auto &resolved = c.model.types.get(e.sqlType);
        if (const auto *declared = preparedParameterType(q, e)) type = *declared;
        else if (pgTypeIsUnresolved(resolved)) type.flavor = "postgres-bind-parameter";
        else type = resolved;
      }
      break;
    case ExprKind::Number:
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength && googleSqlHexIntegerPrefix(e.value)) {
        auto digits = std::string_view(e.value).substr(2);
        const auto first = digits.find_first_not_of('0');
        if (first == std::string_view::npos) digits = {};
        else digits.remove_prefix(first);
        const auto fits32 = digits.size() < 8 || (digits.size() == 8 && digits.front() < '8');
        const auto fits64 = digits.size() < 16 || (digits.size() == 16 && digits.front() < '8');
        type.family = fits64 ? TypeFamily::Integer : TypeFamily::Numeric;
        if (fits64) {
          type.bits = fits32 ? 32 : 64;
          type.unsignedInteger = false;
        } else type.scale = 0;
        type.nullability = Nullability::NotNull;
        break;
      }
      { const auto &numSpec = dialectSpecFor({c.dialect, c.options.extension});
      const bool digitsOnly = e.value.find_first_not_of("0123456789") == std::string::npos;
      const auto numTraits = dialectTypeTraits(numSpec.profile);
      if (numTraits.hasYdbTypes) {
        type = e.value.find('.') != std::string::npos ? categoryType(ValueType::Decimal) : sqlServerNumericLiteral(e.value);
        if (e.value.find('.') != std::string::npos) { type.family = TypeFamily::Floating; type.bits = 64; type.nullability = Nullability::NotNull; }
        e.type = valueCategory(type);
      } else if (numSpec.isFamily(DialectFamily::Firebird)) {
        type = firebirdNumericLiteral(e.value, false, featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available);
        e.type = valueCategory(type);
      } else if (numSpec.isFamily(DialectFamily::Postgres) || (numTraits.hasH2TypeSystem && digitsOnly)) {
        type = pgNumericLiteral(e.value, false, c.options.extension);
        if (type.family == TypeFamily::Decimal) e.type = ValueType::Decimal;
      } else if (numSpec.isFamily(DialectFamily::SqlServer)) {
        type = sqlServerNumericLiteral(e.value); e.type = valueCategory(type);
      } else if (numTraits.hasSparkSqlTypeSystem) {
        auto literal = sparkNumericType(e.value, c.options.extension == SqlExtension::Hive);
        if (!literal.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::move(literal.error));
        type = std::move(literal.type); e.type = valueCategory(type);
      } else if (numTraits.hasTrinoTypeSystem && digitsOnly) {
        type = trinoIntegerLiteralType(e.value);
      } else if (numTraits.hasGoogleSqlTypeSystem) {
        const bool integer = googleSqlIntegerToken(e.value);
        type.family = integer ? TypeFamily::Integer : TypeFamily::Floating; type.bits = 64;
        if (integer && !(type.unsignedInteger = false, googleSqlInteger(e.value)))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL integer literal is outside the INT64 range");
        type.nullability = Nullability::NotNull; e.type = valueCategory(type);
      } else if (numTraits.supportsMySqlNativeJson) {
        type = mysqlNumericLiteral(e.value); e.type = valueCategory(type);
      } else type.nullability = Nullability::NotNull;
      } break;
    case ExprKind::Boolean:
      if (e.extraOrEmpty().unresolvedBooleanName) type = {};
      else type.nullability=Nullability::NotNull;
      break;
    case ExprKind::Interval:
      type={};type.family=TypeFamily::Interval;
      if(e.interval) {
        const auto &s=*e.interval;
        type.precision=s.fractionalPrecision;
        type.intervalLeading=s.leading;type.intervalTrailing=s.trailing;type.intervalUnit=s.mysqlUnit;
        type.intervalLeadingPrecision=s.leadingPrecision;
        if(dialectTypeTraits(c.dialect).supportsOracleNumber) {
          if(!type.precision && static_cast<int>(s.leading)>=static_cast<int>(IntervalField::Day))type.precision=6;
          type.intervalLeadingPrecision=s.leadingPrecision.value_or(2);
          type.flavor=static_cast<int>(s.leading)<=static_cast<int>(IntervalField::Month)?"oracle-interval-year-month":"oracle-interval-day-second";
          if (c.options.extension == SqlExtension::Dameng) type = damengIntervalType(s, true);
          const auto literal = inspectQualifiedInterval(c.model.sourceProfile(q), s, e.value);
          if (!literal.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::string(literal.error));
          if (literal.exact) type.nullability = Nullability::NotNull;
        } else if(s.mysqlUnit!=IntervalUnit::None)type.flavor="mysql-interval-expression";
      }
      break;
    case ExprKind::Extract:
      type={};type.family=dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)?TypeFamily::Integer:TypeFamily::Decimal;
      if(type.family==TypeFamily::Integer)type.bits=64;
      if(dialectTypeTraits(c.dialect).supportsOracleNumber && (e.value=="TIMEZONE_REGION" || e.value=="TIMEZONE_ABBR"))type.family=TypeFamily::String;
      type.nullability=child(0).nullability;
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength) {
        if (e.value == "EPOCH") type.family = TypeFamily::Numeric;
        else {
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = false;
        }
        const auto argument = child(0);
        if (argument.arrayDimensions || argument.family == TypeFamily::Integer ||
            argument.family == TypeFamily::Numeric || argument.family == TypeFamily::Decimal ||
            argument.family == TypeFamily::Floating)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "H2 EXTRACT expects a date, time or interval argument");
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird)) {
        const auto &input = child(0);
        const bool dateField = e.value == "YEAR" || e.value == "MONTH" || e.value == "DAY" ||
                               e.value == "WEEK" || e.value == "WEEKDAY" || e.value == "YEARDAY";
        const bool validInput = input.family == TypeFamily::Timestamp || input.family == TypeFamily::Unknown ||
                                input.family == TypeFamily::Null ||
                                input.family == (dateField ? TypeFamily::Date : TypeFamily::Time);
        if (input.arrayDimensions || (!validInput && input.opaqueName.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "the Firebird EXTRACT field does not exist in the input type");
        const bool fractional = e.value == "SECOND" || e.value == "MILLISECOND";
        type.family = fractional ? TypeFamily::Decimal : TypeFamily::Integer;
        type.bits = fractional ? 32 : 16;
        if (fractional) type.scale = e.value == "SECOND" ? 4 : 1;
      }
      if (c.options.extension == SqlExtension::Dameng) {
        const auto &input = child(0);
        const bool calendar = e.value == "YEAR" || e.value == "MONTH" || e.value == "DAY" || e.value == "WEEK";
        if ((input.family == TypeFamily::Time && calendar) ||
            (input.family == TypeFamily::Date && !calendar))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "DM8 EXTRACT field is not present in the supplied temporal type");
        if (e.value != "SECOND") {
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = false;
        } else if (input.precision) type.scale = input.precision;
      }
      if (dialectTypeTraits(c.dialect).supportsOracleNumber && c.options.extension == SqlExtension::None) {
        const auto &input = child(0);
        const bool yearMonth = e.value == "YEAR" || e.value == "MONTH";
        const bool dayTime = e.value == "DAY" || e.value == "HOUR" || e.value == "MINUTE" || e.value == "SECOND";
        if (input.family == TypeFamily::Interval &&
            ((input.flavor == "oracle-interval-year-month" && !yearMonth) ||
             (input.flavor == "oracle-interval-day-second" && !dayTime)))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "Oracle EXTRACT field is incompatible with the interval family");
      }
      if(dialectTypeTraits(c.dialect).supportsOracleNumber && child(0).flavor=="oracle-date" && e.value!="YEAR" && e.value!="MONTH" && e.value!="DAY")
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"Oracle EXTRACT treats DATE as ANSI DATE; this field requires TIMESTAMP or a compatible interval");
      break;
    case ExprKind::TypedLiteral:
      if(e.castType) {
        validate(*e.castType, TypeUse::Literal, q);
        const bool profileLiteral = dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem ||
            dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres ||
            c.options.extension == SqlExtension::AlloyDb || c.options.extension == SqlExtension::Dameng;
        const auto resolved = profileLiteral
            ? resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Literal)
            : resolveDeclaredType(*e.castType, c.dialect, TypeUse::Literal);
        type=resolved.error.empty()?resolved.type:SqlType{};
        bool provenLiteral = false;
        if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && c.options.extension == SqlExtension::None) {
          if (const auto issue = mySqlCalendarLiteralIssue(e); !issue.empty())
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::string(issue));
        }
        if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && c.options.extension == SqlExtension::None &&
            (type.family == TypeFamily::Time || type.family == TypeFamily::Timestamp)) {
          const auto point = e.value.find('.');
          const auto start = type.family == TypeFamily::Time ? 8u : 19u;
          if (e.value.size() == start) type.precision = 0;
          else if (point == start && e.value.size() > start + 1 && e.value.size() <= start + 7 &&
                   e.value.find_first_not_of("0123456789", start + 1) == std::string::npos)
            type.precision = static_cast<int>(e.value.size() - start - 1);
        }
        if (c.options.extension == SqlExtension::Dameng && resolved.error.empty()) {
          const auto literal = inspectDamengTemporalLiteral(type.family, e.value);
          provenLiteral = literal.portable;
          if (!literal.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::string(literal.error));
          else if (type.family != TypeFamily::Date) {
            type.timeZone = literal.zoned ? TimeZoneKind::With : TimeZoneKind::Without;
            type.precision = type.family == TypeFamily::Time ? std::min(literal.precision, 6) : literal.precision;
          }
        }
        if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem && resolved.error.empty() &&
            ((type.family == TypeFamily::Date && !googleSqlDateLiteral(e.value)) ||
             (type.family == TypeFamily::Time && !googleSqlTimeLiteral(e.value)) ||
             (type.family == TypeFamily::Decimal && !googleSqlDecimalLiteral(e.value, type))))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "invalid GoogleSQL typed literal");
        if (dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres || type.flavor == "cockroach-vector")
          checkPostgresVectorLiteral(type, e.value, e.origin);
        if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVector(type))
          checkAlloyDbVectorLiteral(type, e.value, e.origin);
        if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird) &&
            (type.family == TypeFamily::Date || type.family == TypeFamily::Time || type.family == TypeFamily::Timestamp)) {
          const bool modern = featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available;
          const auto literal = inspectFirebirdTemporalLiteral(type.family, e.value, !modern);
          const auto valueOrigin = [&] {
            const auto token = std::lower_bound(c.tokens.begin(), c.tokens.end(), e.origin.end,
                [](const Token &entry, std::size_t end) { return entry.range.end < end; });
            if (token == c.tokens.end() || token->kind != TokenKind::String || token->range.end != e.origin.end)
              return e.origin;
            if (!literal.zone.empty()) {
              if (const auto map = SqlLiteralMap::create(c.dialect, c.options, c.source.text(), token->range,
                                                        e.value.size(), [&] { checkStop(c); })) {
                const auto begin = static_cast<std::size_t>(literal.zone.data() - e.value.data());
                return map->sourceRange({begin, begin + literal.zone.size()}).value_or(token->range);
              }
            }
            return token->range;
          };
          if (!literal.error.empty() && !modern &&
              !inspectFirebirdTemporalLiteral(type.family, e.value, false).zone.empty()) {
            c.report(DiagnosticCode::UnsupportedVersion, valueOrigin(), "zoned temporal literals require Firebird 4 or later");
          } else if (!literal.error.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, valueOrigin(), std::string(literal.error));
          } else if (literal.relative && modern) {
            c.report(DiagnosticCode::UnsupportedVersion, valueOrigin(),
                     "relative typed datetime literals require Firebird 3 or earlier. Use a CAST or current datetime expression");
          } else if (type.family != TypeFamily::Date) {
            type.timeZone = literal.zone.empty() ? TimeZoneKind::Without : TimeZoneKind::With;
          }
        }
        // Custom input functions and SQL modes may reject or alter a value.
        // Parsing syntax alone is not proof of a non-null successful value.
        type.nullability = provenLiteral ? Nullability::NotNull : Nullability::Unknown;
      }
      break;
    case ExprKind::Collate: {
      type = child(0);
      const auto family = type.family;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) &&
          (family == TypeFamily::Null || type.flavor == "untyped-string-literal")) {
        const auto nullable = type.nullability;
        type = catalogTypeFromText(c.dialect, "text").value_or(SqlType{});
        type.nullability = nullable;
      }
      if ((dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) || dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer)) &&
          !(c.options.extension == SqlExtension::OpenGauss && type.family == TypeFamily::Binary) && definitelyNonCollatable(type))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "COLLATE requires a collatable character expression");
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && !e.name.empty() && type.characterSet.size() == 1) {
        const auto collation = asciiUpper(e.name.front());
        auto requested = collation.substr(0, collation.find('_'));
        auto actual = asciiUpper(type.characterSet.front());
        if (requested == "UTF8MB3") requested = "UTF8";
        if (actual == "UTF8MB3") actual = "UTF8";
        if (requested != actual && (requested == "BINARY" || collation.find('_') != std::string::npos)) {
          const auto recognized = std::any_of(std::begin(mySqlLiteralCharsets), std::end(mySqlLiteralCharsets),
              [&](std::string_view name) { return asciiUpper(name) == requested; });
          if (recognized)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "COLLATE character set differs from the literal character set");
        }
      }
      type.collation = e.name;
      e.type = valueCategory(type);
      break;
    }
    case ExprKind::AtTimeZone:
      type = e.castType ? mySqlUtcCastType(q, e, operands.front()) : timeZoneType(q, e, operands);
      e.routineVolatility = FunctionVolatility::Stable;
      break;
    case ExprKind::TypeAnnotation:
      if (e.castType && e.operands.size() == 1 && c.options.extension == SqlExtension::CockroachDb) {
        const auto declared = resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Cast);
        if (!declared.error.empty()) {
          c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, declared.error);
          type = {};
          break;
        }
        type = declared.type;
        const auto &input = q.expressions.at(e.operands.front());
        if (cockroachAnnotationMismatch(input, child(0), type))
          c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin,
                   "类型标注与表达式的类型不一致，如需转换请使用 CAST");
        type.nullability = child(0).nullability;
        const auto shape = arrayShapes.find({query, e.operands.front()});
        if (type.arrayDimensions && shape != arrayShapes.end())
          arrayShapes.insert_or_assign(std::make_pair(query, id), shape->second);
      } else if (e.castType) {
        const auto resolved = resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Cast);
        type = resolved.error.empty() ? resolved.type : SqlType{};
      } else if (!e.name.empty()) {
        type = categoryType(typeCategory(e.name, c.dialect));
      }
      break;
    case ExprKind::Cast:case ExprKind::Convert:
      if(e.castType) {
        validate(*e.castType, TypeUse::Cast, q);
        const auto ivory = c.options.extension == SqlExtension::IvorySql
            ? resolveIvorySqlType(*e.castType, q.context.ivorySqlMode, TypeUse::Cast) : std::nullopt;
        const auto resolved = ivory ? *ivory : resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Cast);
        if (ivory && !ivory->error.empty() && e.castType->name.size() == 1)
          c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, ivory->error);
        type=resolved.error.empty()?resolved.type:SqlType{};
        if (isDorisGrammar(c.options.extension) && e.kind == ExprKind::Cast && operands.size() == 1 &&
            resolved.error.empty())
          dorisCastParameters(q, e.operands.front(), type, 0);
        if (isDorisGrammar(c.options.extension) && operands.size() == 1 && type.structured)
          detail::checkDorisCastShape(c, operands.front(), type, *e.castType);
        if (dialectTypeTraits(c.dialect).hasCubridCollections && !operands.empty()) {
          const auto input = child(0);
          if ((cubridCollectionType(type) && cubridKnownScalar(input)) ||
              (cubridCollectionType(input) && (valueCategory(type) == ValueType::Integer ||
                                                valueCategory(type) == ValueType::Decimal)))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "CUBRID cannot cast between a collection and this scalar type");
        }
        if ((dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres ||
             type.flavor == "cockroach-vector") && !e.operands.empty()) {
          const auto &input = q.expressions.at(e.operands.front());
          if (input.kind == ExprKind::String)
            checkPostgresVectorLiteral(type, input.value, input.origin);
          else if (const auto kind = postgresVectorKind(type);
                   kind != PostgresVectorKind::None && kind != PostgresVectorKind::Bit) {
            const auto &source = child(0);
            const auto sourceKind = postgresVectorKind(source);
            std::optional<std::uint64_t> dimensions;
            if (sourceKind != PostgresVectorKind::None && sourceKind != PostgresVectorKind::Bit)
              dimensions = source.length;
            // ARRAY(SELECT ...) has a runtime cardinality. Only a direct list
            // constructor gives a width without inspecting the database.
            if (input.kind == ExprKind::ArrayConstructor && !input.query) {
              dimensions = input.operands.size();
              for (const auto item : input.operands) {
                tick(depth);
                const auto &element = q.expressions.at(item);
                if (element.kind == ExprKind::Null || element.kind == ExprKind::ArrayConstructor ||
                    c.model.types.get(element.sqlType).arrayDimensions) {
                  c.report(DiagnosticCode::InvalidQueryShape, element.origin,
                           "vector inputs require a one-dimensional array without NULL elements");
                  dimensions.reset();
                  break;
                }
              }
            }
            if (dimensions) {
              const auto maximum = kind == PostgresVectorKind::Sparse ? 1'000'000'000u : 16'000u;
              if (!*dimensions || (type.flavor != "cockroach-vector" && *dimensions > maximum))
                c.report(DiagnosticCode::InvalidQueryShape, input.origin, "input length is outside the vector dimension range");
              else if (type.length && type.length != dimensions)
                c.report(DiagnosticCode::InvalidQueryShape, e.origin, "vector cast cannot change the number of dimensions");
              else type.length = dimensions;
            }
          }
        }
        if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVector(type) && !e.operands.empty()) {
          const auto &input = q.expressions.at(e.operands.front());
          if (input.kind == ExprKind::String) checkAlloyDbVectorLiteral(type, input.value, input.origin);
        }
        if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && sqlServerMethodOwner(type.opaqueName) == SqlServerMethodOwner::HierarchyId &&
            child(0).family == TypeFamily::Integer)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "SQL Server does not support an integer cast to hierarchyid");
        type.nullability=child(0).nullability==Nullability::Nullable?Nullability::Nullable:Nullability::Unknown;
        if (e.kind == ExprKind::Convert && dialectTypeTraits(c.dialect).supportsMySqlNativeJson &&
            (e.value == "CAST CHARACTER SET" || e.value == "CONVERT USING") && e.name.size() == 1) {
          type.characterSet = {mySqlLiteralCharacterSet("_" + e.name.front())};
          if (type.characterSet.front() == "binary") type.family = type.length ? TypeFamily::Binary : TypeFamily::Bytes;
        } else if (e.kind==ExprKind::Convert && (e.value!="CONVERT" ||
            (e.operands.size()==2 && child(1).nullability==Nullability::Nullable)))
          type.nullability=Nullability::Nullable;
        if (type.arrayDimensions && e.operands.size()==1) {
          const auto known=arrayShapes.find({query,e.operands.front()});
          if (known!=arrayShapes.end()) {
            arrayShapes.insert_or_assign(std::make_pair(query,id),known->second);
          }
        }
      } else if (!e.name.empty()) {
        type = categoryType(typeCategory(e.name, c.dialect));
      }
      break;
    case ExprKind::SqlServerTypeMethod: {
      const bool scoped = e.value == "::";
      const auto owner = scoped ? sqlServerMethodOwner(e.name, true) : sqlServerMethodOwner(child(0).opaqueName);
      if (!owner) {
        if (!scoped && child(0).family != TypeFamily::Unknown && child(0).family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "SQL Server type methods require a CLR or XML receiver");
        break;
      }
      const auto *method = sqlServerTypeMethod(*owner, e.name.back(), scoped);
      if (!method) {
        c.report(DiagnosticCode::UnknownRoutine, e.origin,
                 std::string(sqlServerMethodOwnerName(*owner)) + " has no matching case-sensitive method " + e.name.back());
        break;
      }
      const std::size_t actual = operands.size() - (scoped ? 0u : 1u);
      if (actual != method->arity) {
        c.report(DiagnosticCode::RoutineArgumentCount, e.origin,
                 std::string(method->name) + " requires " + std::to_string(method->arity) + " argument(s)");
        break;
      }
      if (*owner == SqlServerMethodOwner::HierarchyId && method->name == "GetAncestor" &&
          child(0).nullability == Nullability::NotNull)
        if (const auto depth = exactSignedIntegerLiteral(q, e.operands[1]); depth && *depth < 0)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
                   "GetAncestor does not accept a negative level count");
      if (*owner == SqlServerMethodOwner::Xml) {
        if (!q.context.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "XML scalar methods require SET QUOTED_IDENTIFIER ON");
        for (std::size_t i = 1; i < e.operands.size(); ++i) {
          const auto &argument = q.expressions.at(e.operands[i]);
          if (argument.kind != ExprKind::String)
            c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                     i == 1 ? "the XML method's XQuery argument must be a string literal" :
                              "the XML value method's SQL type must be a string literal");
        }
      }
      if (method->result == SqlServerMethodResult::LiteralType) {
        const auto &result = q.expressions.at(e.operands[2]);
        if (result.kind != ExprKind::String || result.value.size() > 4096) break;
        const auto resolved = sqlServerXmlValueType(result.value);
        if (!resolved || sqlServerForbiddenXmlValueType(*resolved)) {
          c.report(DiagnosticCode::InvalidQueryShape, result.origin,
                   "invalid SQL type for the XML value method");
          break;
        }
        type = *resolved;
        type.nullability = Nullability::Nullable;
      } else {
        type = sqlServerFixedMethodType(*method);
      }
      e.type = valueCategory(type);
      break;
    }
    case ExprKind::Exists:type=categoryType(ValueType::Boolean,Nullability::NotNull);break;
    case ExprKind::TruthTest:
      if (dialectTypeTraits(c.dialect).hasHsqlDbTypeRules) {
        const auto input = child(0);
        if (e.value == "IS TRUE" || e.value == "IS NOT FALSE") {
          // HyperSQL reduces these forms to their operand, including its type.
          type = input;
        } else if (e.value == "IS UNKNOWN" || e.value == "IS NOT UNKNOWN") {
          type = categoryType(ValueType::Boolean, Nullability::NotNull);
        } else {
          if (input.arrayDimensions || input.structured ||
              (input.family != TypeFamily::Boolean && input.family != TypeFamily::Unknown &&
               input.family != TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                     "HyperSQL requires a boolean operand for this truth test");
          type = categoryType(ValueType::Boolean, input.nullability);
        }
        break;
      }
      [[fallthrough]];
    case ExprKind::IsNull:
    case ExprKind::CouchbasePresenceTest:
      type=categoryType(ValueType::Boolean,Nullability::NotNull);break;
    case ExprKind::CouchbaseMissing:
      type.flavor = "missing";
      break;
    case ExprKind::CouchbaseObject:
      type.flavor = "json-object";
      break;
    case ExprKind::CouchbaseSlice:
      type.flavor = "json-array";
      type.arrayDimensions = 1;
      break;
    case ExprKind::CouchbaseField:
      break;
    case ExprKind::PostgresJsonPredicate:
      type = categoryType(ValueType::Boolean, child(0).nullability);
      break;
    case ExprKind::Subquery:
      if (dialectParserTraits(c.dialect).allowsEmptyIdentifierName) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
        break;
      }
      type = e.query && c.model.queries.at(e.query - 1).ext().googleSqlValueTable
          ? googleSqlValueType(c.model.queries.at(e.query - 1), depth + 1)
          : projected(e.query, 0, depth + 1);
      type.nullability = Nullability::Nullable;
      break;
    case ExprKind::Unary:
      if(e.value=="IS NULL" || e.value=="IS NOT NULL")type=categoryType(ValueType::Boolean,Nullability::NotNull);
      else {type=e.value=="NOT"?categoryType(ValueType::Boolean):child(0);type.nullability=combined(operands);}
      if (e.value == "PRIOR") type.nullability = Nullability::Nullable;
      if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem && e.value == "-" && type.family == TypeFamily::Integer) {
        const auto &operand = q.expressions.at(e.operands.front());
        if (operand.kind == ExprKind::Number && googleSqlInteger(operand.value) == std::numeric_limits<std::int64_t>::min())
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "negating the GoogleSQL INT64 minimum would overflow");
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && e.value == "-" && e.operands.size() == 1) {
        // PostgreSQL folds chains of raw negative constants before choosing
        // int4/int8/numeric. Unary plus and casts remain actual operators.
        auto operand = e.operands.front();
        bool negative = true;
        while (operand && operand < q.expressions.size()) {
          tick(depth + 1);
          const auto &inner = q.expressions[operand];
          if (inner.kind == ExprKind::Number) {
            type = pgNumericLiteral(inner.value, negative, c.options.extension);
            break;
          }
          if (inner.kind != ExprKind::Unary || inner.value != "-" || inner.operands.size() != 1) break;
          negative = !negative;
          operand = inner.operands.front();
        }
      }
      if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && e.value == "-" && e.operands.size() == 1 &&
          mysqlArithmeticNumeric(type)) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = mysqlNumericLiteral(inner.value, true);
        } else {
          if (type.family == TypeFamily::Integer) type.bits.reset();
          type.unsignedInteger = false;
        }
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && e.value == "-" && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = sqlServerNumericLiteral(inner.value, true);
        } else if (tsqlNumericRank(type) == 1) {
          type.bits = 16;
          type.unsignedInteger = false;
        }
      }
      if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem && (e.value == "-" || e.value == "+") && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number && inner.value.find_first_not_of("0123456789") == std::string::npos)
          type = trinoIntegerLiteralType(inner.value, e.value == "-");
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird) && e.value == "-" && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = firebirdNumericLiteral(inner.value, true,
              featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available);
          e.type = valueCategory(type);
        }
      }
      break;
    case ExprKind::LikeEscape: {
      type=categoryType(ValueType::Boolean);
      type.nullability=combined(operands);
      if (e.operands.size()!=3) {
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"LIKE ESCAPE requires three operands");
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && postgresSimilarMatchOperator(e.value))
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (pgKnownNonText(operands[i]))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL SIMILAR TO expects text operands");
      const auto &escape=q.expressions.at(e.operands[2]);
      if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson && escape.kind==ExprKind::Null)
        type.nullability=combined(std::vector<SqlType>{operands[0],operands[1]});
      if (dialectTypeTraits(c.dialect).supportsOracleNumber && escape.kind==ExprKind::String && escape.value.empty())
        type.nullability=Nullability::Nullable;
      if (escape.kind==ExprKind::String) {
        const auto escTraits=dialectTypeTraits(c.dialect);
        const auto characters=escTraits.usesByteLengthEscape?escape.value.size():std::count_if(escape.value.begin(),escape.value.end(),
            [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
        const bool emptyAllowed=escTraits.allowsEmptyEscapeString ||
            (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && !c.options.mysqlNoBackslashEscapes);
        if (characters!=1 && !(emptyAllowed && characters==0))
          c.report(DiagnosticCode::InvalidQueryShape,escape.origin,
                   escTraits.usesByteLengthEscape?"TiDB ESCAPE requires one byte (or an empty string)":
                   "ESCAPE requires one character (or an empty string where supported)");
      }
      break;
    }
    case ExprKind::Binary: {
      const auto a=child(0),b=child(1);
      if (postgresDistanceOperator(c.model.sourceProfile(q), e.value) != PostgresDistance::None) {
        type = {};
      } else if (e.value == "DIV") {
        type = categoryType(ValueType::Integer);
      } else if (c.options.extension == SqlExtension::DuckDb && (e.value == "/" || e.value == "//")) {
        type = {};
      } else if (c.options.extension == SqlExtension::EdbAdvancedServer && (e.value == "**" || e.value == "^")) {
        type = categoryType(ValueType::Decimal);
      } else if (e.value == "+" || e.value == "-" || e.value == "*" || e.value == "/" || e.value == "%") {
        const auto aCat = valueCategory(a), bCat = valueCategory(b);
        const bool numeric =
            (aCat == ValueType::Integer || aCat == ValueType::Decimal) &&
            (bCat == ValueType::Integer || bCat == ValueType::Decimal);
        if (numeric) {
          const auto opType = e.value == "/" && (dialectTypeTraits(c.dialect).supportsOracleNumber || dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql))
              ? ValueType::Decimal
              : (aCat == bCat ? aCat : ValueType::Decimal);
          type = categoryType(opType);
        }
      } else if (e.value == "->") {
        type = {};
      } else if (e.value == "->>" || e.value == "CONCAT") {
        type = categoryType(ValueType::String);
      } else {
        type = categoryType(ValueType::Boolean);
      }
      if (dialectTypeTraits(c.dialect).hasCubridCollections && (cubridCollectionType(a) || cubridCollectionType(b)) &&
          (e.value == "+" || e.value == "-" || e.value == "*" || e.value == "/")) {
        if (e.value == "/" || cubridKnownScalar(a) || cubridKnownScalar(b)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "CUBRID collection arithmetic requires two collections and an operator of +, - or *");
        } else if (cubridCollectionType(a) && cubridCollectionType(b)) {
          const auto &left = *a.structured, &right = *b.structured;
          auto kind = StructuredTypeKind::CubridMultiset;
          if (left.kind == StructuredTypeKind::CubridSet && right.kind == StructuredTypeKind::CubridSet)
            kind = StructuredTypeKind::CubridSet;
          else if (left.kind == StructuredTypeKind::CubridSequence && right.kind == StructuredTypeKind::CubridSequence &&
                   e.value == "+")
            kind = StructuredTypeKind::CubridSequence;
          std::vector<SqlType> domains;
          if (!left.fields.empty() && !right.fields.empty()) {
            domains = left.fields;
            if (e.value == "+") domains.insert(domains.end(), right.fields.begin(), right.fields.end());
          }
          type = cubridCollectionResult(kind, domains, combined(operands), c.options.limits.columnsPerQuery);
        } else if (a.family == TypeFamily::Null || b.family == TypeFamily::Null) {
          type = cubridCollectionType(a) ? a : b;
          type.nullability = Nullability::Nullable;
        }
        e.type = valueCategory(type);
        break;
      }
      if (q.context.edbCompatibility && (e.value == "**" || e.value == "^")) {
        const auto numericRank = std::max(pgNumericRank(a), pgNumericRank(b));
        for (std::size_t index = 0; index < operands.size(); ++index) {
          const auto &operand = operands[index];
          const auto category = knownPgCategory(operand);
          if (operand.arrayDimensions || (category && *category != PgTypeCategory::Numeric &&
                                          *category != PgTypeCategory::Text && operand.opaqueName.empty()))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                     "EDB exponentiation requires numeric operands");
        }
        if (numericRank >= 5) {
          type.family = TypeFamily::Floating;
          type.bits = 64;
        } else if (knownPgCategory(a) == PgTypeCategory::Numeric && knownPgCategory(b) == PgTypeCategory::Numeric) {
          type.family = TypeFamily::Numeric;
        }
        type.nullability = combined(operands);
        e.type = valueCategory(type);
        break;
      }
      if (q.context.edbCompatibility && q.context.edbCompatibility->concatenateNullAsEmpty && e.value == "CONCAT") {
        const auto text = [](const SqlType &input) {
          return !input.arrayDimensions && input.opaqueName.empty() && (input.family == TypeFamily::String ||
              input.family == TypeFamily::Character || input.family == TypeFamily::VarCharacter ||
              input.family == TypeFamily::Null || pgUntyped(input));
        };
        if (text(a) && text(b)) {
          type = categoryType(ValueType::String);
          type.nullability = a.nullability == Nullability::NotNull || b.nullability == Nullability::NotNull
              ? Nullability::NotNull : Nullability::Unknown;
          break;
        }
      }
      if (q.ext().h2ActiveMode == SqlExtension::H2Oracle && e.value == "CONCAT" &&
          !a.arrayDimensions && !b.arrayDimensions && a.family != TypeFamily::Unknown && b.family != TypeFamily::Unknown) {
        using Family = TypeFamily;
        const auto binary = [](const SqlType &value) {
          return value.family == Family::Null || value.family == Family::Binary ||
              value.family == Family::VarBinary || value.family == Family::Bytes;
        };
        const bool bothBinary = binary(a) && binary(b);
        type.family = bothBinary ? Family::VarBinary : Family::VarCharacter;
        type.lengthUnit = bothBinary ? LengthUnit::Bytes : LengthUnit::Utf16CodeUnits;
        type.nullability = bothBinary ? combined(operands) :
            a.nullability == Nullability::NotNull || b.nullability == Nullability::NotNull
                ? Nullability::NotNull : Nullability::Nullable;
        if (a.length && b.length && a.lengthUnit == type.lengthUnit && b.lengthUnit == type.lengthUnit &&
            *a.length <= std::numeric_limits<std::uint64_t>::max() - *b.length)
          type.length = *a.length + *b.length;
        else if (!bothBinary && a.family == Family::Null) type.length = b.length;
        else if (!bothBinary && b.family == Family::Null) type.length = a.length;
        break;
      }
      if (c.options.extension == SqlExtension::MariaDbOracle && e.value == "CONCAT") {
        type = mariaDbOracleConcatType(operands);
        break;
      }
      if (dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres ||
          c.options.extension == SqlExtension::CockroachDb) {
        const auto distance = postgresDistanceOperator(c.model.sourceProfile(q), e.value);
        if (distance != PostgresDistance::None) {
          type = postgresDistanceType(q, e, distance, operands);
          e.type = valueCategory(type);
          break;
        }
      }
      if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVectorDistance(e.value)) {
        const auto dimensions = [&](SqlType input, ExprId id) -> std::optional<std::uint64_t> {
          const auto &expr = q.expressions.at(id);
          if (isAlloyDbVector(input)) return input.length;
          if (expr.kind == ExprKind::String) {
            input.length.reset();
            checkAlloyDbVectorLiteral(input, expr.value, expr.origin);
            return input.length;
          }
          if (input.arrayDimensions || (input.family != TypeFamily::Unknown && input.family != TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "AlloyDB distance operators require vector operands");
          return {};
        };
        const auto left = dimensions(a, e.operands.at(0));
        const auto right = dimensions(b, e.operands.at(1));
        if (left && right && left != right)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "AlloyDB vector distance requires equal dimensions");
        type.family = TypeFamily::Floating;
        type.bits = 64;
        type.nullability = combined(operands);
        break;
      }
      if (isInterSystemsSql(c.dialect) && (e.value == "%STARTSWITH" || e.value == "[")) {
        type = categoryType(ValueType::Boolean, combined(operands));
        break;
      }
      if (dialectTypeTraits(c.dialect).hasAccessTypeRules && e.value == "&") {
        type = categoryType(ValueType::String);
        break;
      }
      if (c.options.extension == SqlExtension::DuckDb && (e.value == "/" || e.value == "//")) {
        type = inferDuckDbDivision(q, e, a, b, c.options.duckDbIntegerDivision);
        type.nullability = Nullability::Nullable;
        e.type = valueCategory(type);
        break;
      }
      if (c.options.extension == SqlExtension::OpenGauss && e.value == "/" &&
          a.family == TypeFamily::Integer && b.family == TypeFamily::Integer &&
          a.opaqueName.empty() && b.opaqueName.empty() && !a.arrayDimensions && !b.arrayDimensions) {
        type.family = TypeFamily::Floating;
        type.bits = 64;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (e.value == "MEMBER OF") {
        const auto &right = q.expressions.at(e.operands.at(1));
        if (right.kind == ExprKind::Row || nonJsonMySqlType(b.family) ||
            (dialectTypeTraits(c.dialect).hasTiDbTypeRules && right.kind == ExprKind::Null))
          c.report(DiagnosticCode::InvalidQueryShape, right.origin,
                   "MEMBER OF expects a JSON document or JSON text as the right operand");
        if (right.kind == ExprKind::String && !possibleJsonLiteral(right.value, true))
          c.report(DiagnosticCode::InvalidQueryShape, right.origin,
                   "invalid JSON text on the right of MEMBER OF");
        type.family = TypeFamily::Boolean;
        type.nullability = combined(operands);
        break;
      }
      if (dialectTypeTraits(c.dialect).allowsMySqlJsonOps && (e.value == "->" || e.value == "->>")) {
        const auto &path = q.expressions.at(e.operands[1]);
        if (nonJsonMySqlType(a.family))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
                   "JSON column-path operator requires a JSON document or JSON text");
        if (c.options.extension != SqlExtension::StarRocks && !possibleMySqlJsonPath(path.value))
          c.report(DiagnosticCode::InvalidQueryShape, path.origin, "invalid MySQL JSON path");
        if (e.value == "->>") {
          type = categoryType(ValueType::String);
          type.characterSet = {"utf8mb4"};
        } else {
          type = {};
          type.opaqueName = {"json"};
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      const bool pg=dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres),ora=dialectTypeTraits(c.dialect).supportsOracleNumber;
      if (ora && c.options.extension == SqlExtension::None &&
          a.family == TypeFamily::Interval && b.family == TypeFamily::Interval &&
          ((a.flavor == "oracle-interval-year-month" && b.flavor == "oracle-interval-day-second") ||
           (b.flavor == "oracle-interval-year-month" && a.flavor == "oracle-interval-day-second")) &&
          (e.value == "+" || e.value == "-" || e.value == "=" || e.value == "<>" ||
           e.value == "<" || e.value == ">" || e.value == "<=" || e.value == ">="))
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
                 "Oracle year-month and day-second intervals require matching families");
      if (pg && usesCoreSqlGrammar(c.options.extension) &&
          (postgresOverlapOrRangeOperator(e.value) ||
           ((e.value == "@>" || e.value == "<@") && (a.arrayDimensions || b.arrayDimensions)))) {
        type = postgresOverlapOrContainment(q, e, operands);
        break;
      }
      if (pg && (postgresRegexMatchOperator(e.value) || postgresSimilarMatchOperator(e.value))) {
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (pgKnownNonText(operands[i]))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL " + e.value + " expects text operands");
        type = categoryType(ValueType::Boolean);
        type.nullability = combined(operands);
        break;
      }
      if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonOperators)) {
        if (const auto op = postgresJsonOperator(e.value)) {
          type = postgresJsonBinary(q, e, *op, operands);
          break;
        }
        const bool jsonb = postgresNativeType(a, "jsonb");
        const bool jsonbConcat = e.value == "CONCAT" &&
            ((jsonb && (postgresNativeType(b, "jsonb") || pgUntyped(b))) ||
             (postgresNativeType(b, "jsonb") && pgUntyped(a)));
        if (jsonb && e.value == "-") {
          type = postgresJsonBinary(q, e,
              {b.arrayDimensions ? PostgresOperatorOperand::Keys : PostgresOperatorOperand::KeyOrIndex,
               PostgresOperatorResult::Jsonb, false}, operands);
          break;
        }
        if (jsonbConcat) {
          if (!hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonMutationOperators)) {
            if (jsonb && postgresNativeType(b, "jsonb"))
              requireJsonFeature(SqlFeature::PostgresJsonMutationOperators, e.origin, "JSONB concatenation operator", "9.5");
            type = {};
            break;
          }
          type = jsonb ? a : b;
          type.nullability = combined(operands);
          break;
        }
      }
      if (q.ext().h2ActiveMode && supportsH2ModeFeature(*q.ext().h2ActiveMode, H2ModeFeature::TextPlus) && e.value == "+" &&
          !a.arrayDimensions && !b.arrayDimensions) {
        const auto text = [](const SqlType &value) {
          return value.family == TypeFamily::Character || value.family == TypeFamily::VarCharacter ||
                 value.family == TypeFamily::String;
        };
        if (text(a) && text(b)) {
          type = categoryType(ValueType::String);
          type.nullability = combined(operands);
          break;
        }
        const auto number = [](const SqlType &value) {
          return value.family == TypeFamily::Integer || value.family == TypeFamily::Floating ||
                 value.family == TypeFamily::Numeric || value.family == TypeFamily::Decimal;
        };
        if ((text(a) && number(b)) || (text(b) && number(a))) {
          type = number(a) ? a : b;
          type.nullability = combined(operands);
          break;
        }
      }
      if(e.value=="+" || e.value=="-") {
        const auto dateTime=[](const SqlType &t){return t.family==TypeFamily::Date || t.family==TypeFamily::Time || t.family==TypeFamily::Timestamp;};
        const auto legacySqlServerDate = [](const SqlType &value) {
          return value.family == TypeFamily::Timestamp && !value.arrayDimensions &&
                 (value.flavor == "datetime" || value.flavor == "smalldatetime");
        };
        const auto numericDays = [](const SqlType &value) {
          return !value.arrayDimensions && value.opaqueName.empty() &&
              (value.family == TypeFamily::Integer || value.family == TypeFamily::Decimal ||
               value.family == TypeFamily::Numeric || value.family == TypeFamily::Floating);
        };
        if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && legacySqlServerDate(a) && numericDays(b)) type = a;
        else if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) && legacySqlServerDate(b) && numericDays(a)) type = b;
        else if(dateTime(a) && b.family==TypeFamily::Interval) {
          type=a;
          if(pg && a.family==TypeFamily::Date){type.family=TypeFamily::Timestamp;type.timeZone=TimeZoneKind::Without;}
          // MySQL returns DATETIME for DATE + sub-day intervals, DATE for
          // year/month/day units; unknown units must not invent one domain.
          if(!pg && !ora && a.family==TypeFamily::Date) {
            const auto u=b.intervalUnit;
            if(u!=IntervalUnit::Year && u!=IntervalUnit::Quarter && u!=IntervalUnit::Month && u!=IntervalUnit::Week && u!=IntervalUnit::Day && u!=IntervalUnit::YearMonth)
              {type.family=TypeFamily::Timestamp;type.flavor="datetime";}
          }
        } else if(e.value=="+" && a.family==TypeFamily::Interval && dateTime(b)) {
          type=b;if(pg && b.family==TypeFamily::Date){type.family=TypeFamily::Timestamp;type.timeZone=TimeZoneKind::Without;}
          else if(!pg && !ora && b.family==TypeFamily::Date)type={}; // infer conservatively until unit-specific symmetry is validated.
        } else if(a.family==TypeFamily::Interval && b.family==TypeFamily::Interval) {
          type=common({a,b});if(type.family==TypeFamily::Unknown && pg){type={};type.family=TypeFamily::Interval;}
        } else if(pg && a.family==TypeFamily::Date && b.family==TypeFamily::Integer)type=a;
        else if(pg && e.value=="-" && a.family==TypeFamily::Date && b.family==TypeFamily::Date)type=categoryType(ValueType::Integer);
        else if((pg || ora) && e.value=="-" && a.family==TypeFamily::Timestamp && b.family==TypeFamily::Timestamp) {
          type={};type.family=ora && a.flavor=="oracle-date" && b.flavor=="oracle-date"?TypeFamily::Decimal:TypeFamily::Interval;
        }
      }
      if (pg && (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%")) {
        const auto leftRank = pgNumericRank(a), rightRank = pgNumericRank(b);
        if (leftRank && rightRank && (e.value != "%" || std::max(leftRank, rightRank) <= 4)) {
          type = commonResult({a,b});
          // Numeric operators return an unconstrained value even when both
          // operands were declared with the same precision and scale.
          type.precision.reset();
          type.scale.reset();
        }
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer) &&
          (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%")) {
        if (auto numeric = tsqlNumericArithmetic(q, e, a, b)) type = *numeric;
      }
      if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson &&
          (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%" || e.value=="DIV")) {
        if (auto numeric = mysqlNumericArithmetic(q, e, a, b, c.options)) {
          type = *numeric;
          if (a.family == TypeFamily::Boolean || b.family == TypeFamily::Boolean)
            e.type = valueCategory(type);
        }
      }
      type.nullability=combined(operands);
      if (nullComparison(e.value) != NullComparison::None) type.nullability = Nullability::NotNull;
      else if(!pg && (e.value=="/" || e.value=="%" || e.value=="DIV"))type.nullability=Nullability::Nullable;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird)) {
        const bool extended = featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available;
        if (auto numeric = firebirdNumericArithmetic(e.value, a, b, extended)) {
          type = *numeric;
          type.nullability = combined(operands);
          e.type = valueCategory(type);
        }
      }
      break;
    }
    case ExprKind::In:
      type = categoryType(ValueType::Boolean);
      if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem && (e.value == "IN UNNEST" || e.value == "NOT IN UNNEST")) {
        type = googleSqlInUnnest(q, e, child(0), child(1));
        break;
      }
      type.nullability = e.query ? Nullability::Nullable :
          operands.size() == 1 ? Nullability::NotNull : combined(operands);
      break;
    case ExprKind::Quantified: {
      type = categoryType(ValueType::Boolean, Nullability::Nullable);
      const auto op = std::string_view(e.value).substr(0, e.value.find(' '));
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && postgresRegexMatchOperator(op)) {
        if (pgKnownNonText(operands.front()))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "PostgreSQL regular-expression comparison expects text on the left");
        auto item = e.query ? projected(e.query, 0, depth + 1) : child(1);
        if (!e.query) item.arrayDimensions = 0;
        if (pgKnownNonText(item))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "PostgreSQL regular-expression comparison expects a text query column or text array");
        if (e.query || child(1).arrayDimensions) break;
      }
      if (!e.query && dialectSpecFor(c.dialect).isFamily(DialectFamily::Postgres) && operands.size()==2) {
        const auto &array=operands[1];
        const auto location=q.expressions.at(e.operands[1]).origin;
        if (!array.arrayDimensions && array.family!=TypeFamily::Unknown &&
            array.family!=TypeFamily::Null && array.opaqueName.empty())
          c.report(DiagnosticCode::InvalidQueryShape,location,
                   "PostgreSQL ANY, SOME and ALL require an array or a query on the right");
        if (array.arrayDimensions) {
          auto item=array;
          item.arrayDimensions=0;
          const auto left=knownPgCategory(operands.front()),element=knownPgCategory(item);
          if ((left && element && *left!=*element) ||
              (operands.front().arrayDimensions && element && operands.front().opaqueName.empty()))
            c.report(DiagnosticCode::InvalidQueryShape,location,
                     "array elements and the left operand have incompatible PostgreSQL comparison types");
        }
      }
      break;
    }
    case ExprKind::HsqlDbPeriodPredicate:
    case ExprKind::HsqlDbRowOverlaps: {
      const bool explicitPeriod = e.kind == ExprKind::HsqlDbPeriodPredicate;
      const auto input = [&](std::size_t i) -> const ModelExpression & {
        return q.expressions.at(e.operands[i]);
      };
      const auto report = [&](std::size_t i, std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape, input(i).origin, std::move(message));
      };
      for (std::size_t i = 0; i < operands.size(); ++i) {
        const auto &value = operands[i];
        if (!value.arrayDimensions && !value.structured && !value.opaqueName.empty()) continue;
        const auto family = value.family;
        const bool datetime = family == TypeFamily::Date || family == TypeFamily::Timestamp;
        const bool text = family == TypeFamily::Character || family == TypeFamily::VarCharacter ||
                          family == TypeFamily::String;
        const bool permitted = datetime || (explicitPeriod ? text :
            (family == TypeFamily::Time || (i % 2 && family == TypeFamily::Interval)));
        if (value.arrayDimensions || value.structured ||
            (!permitted && family != TypeFamily::Unknown && family != TypeFamily::Null))
          report(i, explicitPeriod ? "HyperSQL period bounds require DATE or TIMESTAMP values" :
                                     "OVERLAPS requires a datetime pair or a datetime and an interval");
      }
      if (explicitPeriod) {
        for (std::size_t i = 0; i + 1 < operands.size(); i += 2) {
          const auto &first = input(i);
          const auto &last = input(i + 1);
          if (first.kind == ExprKind::Null && last.kind == ExprKind::Null)
            report(i + 1, "cast at least one NULL to a datetime type to specify the HyperSQL period");
          if (first.kind == ExprKind::TypedLiteral && last.kind == ExprKind::TypedLiteral &&
              operands[i].family == TypeFamily::Date && operands[i + 1].family == TypeFamily::Date &&
              first.value.size() == 10 && last.value.size() == 10 &&
              googleSqlDateLiteral(first.value) && googleSqlDateLiteral(last.value) && first.value >= last.value)
            report(i + 1, "the end of a HyperSQL period must be later than its start");
        }
      }
      type = categoryType(ValueType::Boolean, combined(operands));
      break;
    }
    case ExprKind::Between:type=categoryType(ValueType::Boolean,combined(operands));break;
    case ExprKind::ClickHouseMap: {
      if (operands.size() % 2) break;
      std::vector<SqlType> keys, values;
      keys.reserve(operands.size() / 2);
      values.reserve(operands.size() / 2);
      for (std::size_t i = 0; i < operands.size(); i += 2) {
        checkStop(c);
        if (!operands[i].arrayDimensions && (operands[i].family == TypeFamily::Null ||
            operands[i].nullability == Nullability::Nullable))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                   "ClickHouse map keys cannot have a nullable type");
        keys.push_back(operands[i]);
        values.push_back(operands[i + 1]);
      }
      // Keep repeated keys in the IR. Common types are inferred per
      // side, without requiring the key and value types to match.
      auto map = std::make_shared<StructuredSqlType>();
      map->kind = StructuredTypeKind::Map;
      map->fields = {common(keys), common(values)};
      type.structured = std::move(map);
      type.nullability = Nullability::NotNull;
      break;
    }
    default:
      inferExpressionTail(query, id, q, e, operands, type, depth);
      break;
    }
    // Grouped source columns may be replaced by NULL in a subtotal. This is a
    // conservative fact even when the same column occurs inside an aggregate.
    if(e.binding && !q.groupingSets.empty()) {
      bool omitted=false;
      for(const auto &set:q.groupingSets) {
        bool retained=false;
        for(auto key:set) {
          const auto &k=q.expressions.at(key);
          if(k.binding && k.binding->scope==e.binding->scope && k.binding->table==e.binding->table && k.binding->column==e.binding->column)retained=true;
        }
        omitted |= !retained;
      }
      if(omitted)type.nullability=Nullability::Nullable;
    }
    if (e.clickHouseOrEmpty().tupleColumnParts) {
      type = clickHouseNamedPath(e, std::move(type));
      e.type = valueCategory(type);
    }
    if (e.dialectOrEmpty().trinoRowColumnParts)
      for (std::size_t i = e.dialectOrEmpty().trinoRowColumnParts; i < e.name.size(); ++i)
        type = trinoRowField(std::move(type), e.name[i], e.dialectOrEmpty().trinoNameRanges->at(i));
    if (type.family != TypeFamily::Unknown || !type.opaqueName.empty() || type.structured || type.arrayDimensions)
      e.type = valueCategory(type);
    e.sqlType=intern(std::move(type));state=2;return c.model.types.get(e.sqlType);
  }


} // namespace type_inference_detail
} // namespace quesail::sql::compiler
