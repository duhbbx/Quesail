#include "type_inference_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <cstdint>
namespace quesail::sql::compiler {
namespace type_inference_detail {

bool TypeInferenceEngine::inferExpressionTail(QueryId query, ExprId id, ModelStatement &q, ModelExpression &e, std::vector<SqlType> &operands, SqlType &type, std::size_t depth) {
  (void)query; (void)depth;
  auto child = [&](std::size_t index) { return index < operands.size() ? operands[index] : SqlType{}; };
  switch (e.kind) {
    case ExprKind::ClickHouseMapFromArrays:
      type = clickHouseMapFromArrays(q, e, operands);
      e.type = valueCategory(type);
      break;
    case ExprKind::ClickHouseMapProjection: {
      if (operands.size() != 1) break;
      const auto &input = operands.front();
      if (!input.arrayDimensions && input.structured && input.structured->kind == StructuredTypeKind::Map) {
        type = clickHouseMapItems(input, e.value == "mapKeys");
        e.type = valueCategory(type);
      } else if (input.arrayDimensions || input.structured || (input.opaqueName.empty() && input.flavor.empty() &&
                 input.family != TypeFamily::Unknown && input.family != TypeFamily::Null)) {
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                 "ClickHouse mapKeys and mapValues require a map");
      }
      break;
    }
    case ExprKind::ClickHouseArrayElementOrNull:
      type = clickHouseSubscript(q, e, operands);
      e.type = valueCategory(type);
      break;
    case ExprKind::ClickHouseTupleElement:
      type = clickHouseTupleElement(q, e, operands);
      e.type = valueCategory(type);
      break;
    case ExprKind::Row:
      if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem && e.castType) {
        const auto declared = resolveDeclaredType(*e.castType, c.model.sourceProfile(), TypeUse::Literal);
        if (!declared.error.empty() || !declared.type.structured || declared.type.structured->fields.size() != operands.size()) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, declared.error.empty() ?
                   "GoogleSQL STRUCT values must match the declared field count" : declared.error);
          break;
        }
        type = declared.type;
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (!googleSqlCoercible(q, e.operands[i], operands[i], type.structured->fields[i], 0))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "GoogleSQL STRUCT field does not coerce to its declared type");
        type.nullability = Nullability::NotNull;
      } else if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem || dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem ||
                 c.options.extension == SqlExtension::ClickHouse ||
                 (dialectTypeTraits(c.dialect).hasSparkSqlTypeSystem && e.value == "STRUCT")) {
        auto row = std::make_shared<StructuredSqlType>();
        row->kind = StructuredTypeKind::Row;
        if (!dialectTypeTraits(c.dialect).hasTrinoTypeSystem) row->names = e.name;
        row->names.resize(operands.size());
        row->fields = operands;
        type.structured = std::move(row);
        type.nullability = Nullability::NotNull;
      }
      break;
    case ExprKind::CubridCollection: {
      auto kind = StructuredTypeKind::CubridSequence;
      if (e.value == "SET") kind = StructuredTypeKind::CubridSet;
      if (e.value == "MULTISET") kind = StructuredTypeKind::CubridMultiset;
      if (e.query) {
        const auto &input = c.model.queries.at(e.query - 1);
        for (std::size_t index = 0; index < input.projections.size(); ++index) {
          tick(depth);
          operands.push_back(projected(e.query, index, depth + 1));
        }
      }
      type = cubridCollectionResult(kind, operands, Nullability::NotNull, c.options.limits.columnsPerQuery);
      break;
    }
    case ExprKind::CubridCollectionPredicate:
      if ((e.value == "IN" || e.value == "NOT IN") && cubridKnownScalar(child(1)))
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
                 "CUBRID IN without parentheses requires a collection");
      type = categoryType(ValueType::Boolean, combined(operands));
      e.type = ValueType::Boolean;
      break;
    case ExprKind::CrateObject: {
      auto fields = std::make_shared<StructuredSqlType>();
      fields->kind = StructuredTypeKind::Row;
      fields->names = e.name;
      fields->fields = std::move(operands);
      type.structured = std::move(fields);
      type.opaqueName = {"OBJECT"};
      type.flavor = "crate-object-literal";
      type.nullability = Nullability::NotNull;
      break;
    }
    case ExprKind::ArrayConstructor:
      if (dialectTypeTraits(c.dialect).hasSnowflakeTypeSystem) {
        type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Snowflake), "ARRAY").value_or(SqlType{});
        type.nullability = Nullability::NotNull;
        break;
      }
      if (dialectParserTraits(c.dialect).allowsEmptyIdentifierName) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
        break;
      }
      if (e.query) {
        const auto &nested = c.model.queries.at(e.query - 1);
        type = nested.ext().googleSqlValueTable ? googleSqlValueType(nested, depth + 1) :
            commonResult({projected(e.query, 0, depth + 1)});
        if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem && type.arrayDimensions) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL ARRAY subqueries cannot produce nested arrays");
          type = {};
        } else if (type.family != TypeFamily::Unknown || !type.opaqueName.empty() || type.structured ||
                   dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem) {
          type.arrayDimensions = 1;
        }
        type.nullability=Nullability::NotNull;
      } else type=arrayType(query,id,e,std::move(operands));
      break;
    case ExprKind::PostgresCompositeWildcard: {
      const auto record = child(0);
      if (!e.extraOrEmpty().expandsComposite)
        c.report(DiagnosticCode::UnsupportedSyntax, e.origin, "composite wildcard is only supported as a projection");
      else if (pgKnownNonJson(record) || pgJsonType(record) ||
               postgresNativeType(record, "oid") || postgresNativeType(record, "uuid"))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard expansion requires a composite value");
      break;
    }
    case ExprKind::TrinoRowField:
      type = trinoRowField(child(0), e.name.front(), e.dialectOrEmpty().trinoNameRanges->front());
      break;
    case ExprKind::PostgresCompositeField: {
      const auto &input = q.expressions.at(e.operands.front());
      const auto &name = e.name.front();
      if (input.kind == ExprKind::Row) {
        std::size_t position = 0;
        if (name.size() > 1 && name.front() == 'f' && name[1] != '0') {
          const auto end = name.data() + name.size();
          const auto parsed = std::from_chars(name.data() + 1, end, position);
          if (parsed.ec != std::errc{} || parsed.ptr != end) position = 0;
        }
        if (position && position <= input.operands.size()) {
          type = expression(q.id, input.operands[position - 1], depth + 1);
        } else {
          c.report(DiagnosticCode::UnknownColumn, e.origin, "field not found in anonymous record: " + name);
        }
        break;
      }
      if (const auto *shape = postgresCompositeDefinition(c.model, input, c.options)) {
        const auto field = std::find_if(shape->columns.begin(), shape->columns.end(),
                                        [&](const auto &column) { return column.name == name; });
        if (field == shape->columns.end()) {
          if (shape->complete)
            c.report(DiagnosticCode::UnknownColumn, e.origin, "field not found in composite value: " + name);
        } else if (input.extraOrEmpty().rowBinding) {
          const auto &row = *input.extraOrEmpty().rowBinding;
          type = binding({row.table, std::size_t(field - shape->columns.begin()), row.scope}, depth + 1);
        } else {
          type = field->sqlType ? *field->sqlType : categoryType(field->type);
        }
        break;
      }
      const auto record = child(0);
      if (pgKnownNonJson(record) || pgJsonType(record) ||
          postgresNativeType(record, "oid") || postgresNativeType(record, "uuid"))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 "field selection requires a composite value");
      break;
    }
    case ExprKind::Subscript: {
      if (isDorisGrammar(c.options.extension)) {
        type = detail::dorisLookup(c, q, e, operands, e.value == ".");
        e.type = valueCategory(type);
        break;
      }
      if (c.options.extension == SqlExtension::ClickHouse) {
        type = clickHouseSubscript(q, e, operands);
        e.type = valueCategory(type);
        break;
      }
      if (dialectParserTraits(c.dialect).allowsEmptyIdentifierName) break;
      if (c.options.extension == SqlExtension::CrateDb) {
        type = inferCrateDbSubscript(c, q, e, operands);
        e.type = valueCategory(type);
        break;
      }
      type=child(0);
      if (c.options.extension == SqlExtension::Redshift) {
        if (type.flavor != "redshift-super" &&
            ((type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) ||
             !type.opaqueName.empty() || type.arrayDimensions || type.structured))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Redshift path navigation requires a SUPER value");
        type = {};
        type.opaqueName = {"super"};
        type.flavor = "redshift-super";
        type.nullability = Nullability::Nullable;
        break;
      }
      if (dialectTypeTraits(c.dialect).hasDrillTypeRules) {
        for (std::size_t i = 1; i < e.operands.size(); ++i) {
          const auto &key = q.expressions.at(e.operands[i]);
          if (key.kind == ExprKind::Number) {
            if (key.value.find_first_not_of("0123456789") != std::string::npos)
              c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Drill array indexes must be nonnegative integer literals");
            if (type.arrayDimensions) --type.arrayDimensions;
            else type = {};
          } else if (type.structured && type.structured->kind == StructuredTypeKind::Row) {
            const auto row = type.structured;
            const auto field = std::find_if(row->names.begin(), row->names.end(), [&](const auto &name) {
              return asciiUpper(name) == asciiUpper(key.value);
            });
            if (field == row->names.end()) {
              c.report(DiagnosticCode::UnknownColumn, key.origin, "unknown Drill field: " + key.value);
              type = {};
            } else type = row->fields.at(static_cast<std::size_t>(field - row->names.begin()));
          } else type = {};
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (isDataFusionSql(c.dialect)) {
        const auto &key = q.expressions.at(e.operands.at(1));
        if (type.structured && type.structured->kind == StructuredTypeKind::Row) {
          const auto &row = *type.structured;
          const auto field = std::find(row.names.begin(), row.names.end(), key.value);
          if (field != row.names.end()) {
            type = row.fields.at(std::size_t(field - row.names.begin()));
            type.nullability = Nullability::Nullable;
            break;
          }
          c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                   "struct field does not exist: " + key.value);
        } else if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "string-key field access requires a struct");
        }
        type = {};
        break;
      }
      if (dialectTypeTraits(c.dialect).hasSnowflakeTypeSystem) {
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Snowflake path access requires a VARIANT, OBJECT or ARRAY value");
        type = {};
        type.opaqueName = {"VARIANT"};
        type.flavor = "snowflake-semi-structured";
        type.nullability = Nullability::Nullable;
        break;
      }
      type.nullability=Nullability::Nullable;
      if (c.options.extension == SqlExtension::DuckDb && type.arrayDimensions) {
        for (const auto axis : e.value)
          if (axis == char(SubscriptKind::Index) && type.arrayDimensions) --type.arrayDimensions;
        break;
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird)) {
        if (type.arrayDimensions) {
          if (static_cast<std::size_t>(type.arrayDimensions) != e.value.size())
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "Firebird subscripts must address every array dimension");
          type.arrayDimensions = 0;
        } else {
          if (type.opaqueName.empty() && type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "Firebird subscripting requires an array value");
          type = {};
        }
        break;
      }
      if (dialectTypeTraits(c.dialect).hasTrinoTypeSystem) {
        static_cast<void>(child(1));
        type = trinoSubscript(q, e, std::move(type));
        break;
      }
      if (dialectTypeTraits(c.dialect).usesUtf16CharLength) {
        if (type.arrayDimensions) --type.arrayDimensions;
        else type = {};
        break;
      }
      const auto nativeJson=[&](std::string_view name) {
        return !type.opaqueName.empty() && type.opaqueName.back()==name &&
            (type.opaqueName.size()==1 || (type.opaqueName.size()==2 && type.opaqueName.front()=="pg_catalog"));
      };
      const bool slice=std::any_of(e.value.begin(),e.value.end(),[](auto axis) {
        return axis!=static_cast<char>(SubscriptKind::Index);
      });
      if (type.arrayDimensions) {
        if (!slice || (c.options.extension == SqlExtension::BigQuery && e.value == "[]")) type.arrayDimensions=0;
        if (e.value.size()>postgresArrayMaxDimensions)
          c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL arrays support at most six subscripts");
        for (std::size_t i=1;i<operands.size();++i) {
          const auto &index=operands[i];
          const auto family=index.family;
          if (index.arrayDimensions || (index.opaqueName.empty() &&
              family!=TypeFamily::Unknown && family!=TypeFamily::Null &&
              family!=TypeFamily::Integer && family!=TypeFamily::Numeric &&
              family!=TypeFamily::Decimal && family!=TypeFamily::Floating))
            c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL array bounds must be coercible to integer");
        }
      } else if (nativeJson("jsonb")) {
        if (!requireJsonFeature(SqlFeature::PostgresJsonbSubscripts, e.origin, "JSONB subscripting", "14")) {
          type = {};
          break;
        }
        if (slice) c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL JSONB subscripts do not support slices");
        for (std::size_t i=1;!slice && i<operands.size();++i) {
          const auto &index=operands[i];
          const auto family=index.family;
          const bool integer=family==TypeFamily::Integer && index.bits.value_or(32)<=32;
          const bool text=family==TypeFamily::String || family==TypeFamily::Character || family==TypeFamily::VarCharacter;
          if (index.arrayDimensions || (index.opaqueName.empty() && family!=TypeFamily::Unknown &&
              family!=TypeFamily::Null && !integer && !text))
            c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL JSONB subscripts require integer or text");
        }
      } else if (lexerDialectTraits(c.dialect).isSparkSql) { type = {}; } else if (nativeJson("json") || (type.opaqueName.empty() && type.family!=TypeFamily::Unknown)) {
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"this PostgreSQL value type does not support subscripting");
        type={};
      } else type={}; // A custom PostgreSQL type may supply its own subscript handler.
      break;
    }
    case ExprKind::Case: {
      std::vector<SqlType> branches;
      for(std::size_t i=e.value=="simple"?2:1;i+1<operands.size();i+=2)branches.push_back(operands[i]);
      if(!operands.empty())branches.push_back(operands.back());
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::SqlServer)) {
        type = tsqlBranchType(q, e, branches);
        e.type = valueCategory(type);
      } else if (dialectTypeTraits(c.dialect).supportsMySqlNativeJson) {
        type = mysqlBranchType(q, e, branches);
        e.type = valueCategory(type);
      } else type = commonResult(branches, e.origin);
      break;
    }
    case ExprKind::BinaryLiteral:
      if (dialectSemanticTraits(c.model.sourceProfile(q)).isNativePostgres ||
          (c.options.extension == SqlExtension::CockroachDb && e.value.compare(0, 2, "B'") == 0)) {
        type = {};
        type.opaqueName = {"bit"};
        type.length = postgresBitLiteralWidth(e.value);
        type.nullability = Nullability::NotNull;
        e.type = ValueType::Unknown;
        break;
      }
      if (e.dialectOrEmpty().firebirdLiteralCharset) {
        type = firebirdEncodedLiteral(e);
        e.type = valueCategory(type);
        break;
      }
      type.family = TypeFamily::VarBinary;
      if (dialectTypeTraits(c.dialect).hasGoogleSqlTypeSystem) type.family = TypeFamily::Bytes;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql) && mySqlBinaryLiteral(e.value)) {
        const auto prefix = asciiUpper(std::string_view(e.value).substr(0, 2));
        const bool quoted = e.value[1] == '\'';
        const bool bits = prefix == "0B" || prefix == "B'";
        const auto count = e.value.size() - 2 - std::size_t(quoted);
        type.length = bits ? (count + 7) / 8 : (count + 1) / 2;
      } else {
        type.length = (e.value.size() + 1) / 2;
      }
      type.lengthUnit = LengthUnit::Bytes;
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::Firebird)) {
        type.family = TypeFamily::Binary;
        type.characterSet = {"OCTETS"};
      }
      if (dialectSpecFor(c.dialect).isFamily(DialectFamily::MySql)) {
        const auto charset = mySqlLiteralCharset(e);
        if (dialectTypeTraits(c.dialect).isMySqlOrMariaDb &&
            (charset == "utf8mb4" || charset == "utf8mb3") &&
            !mySqlBinaryLiteralHasValidUtf8(e.value, charset == "utf8mb4"))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "binary literal contains invalid bytes for character set " + charset);
        type.characterSet = {charset.empty() ? "binary" : charset};
        if (!charset.empty() && charset != "binary") {
          type.family = TypeFamily::String;
          type.length.reset();
          type.lengthUnit = LengthUnit::Unknown;
        }
      }
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::OutputArgument:
    case ExprKind::NamedArgument: type = child(0); break;
    case ExprKind::OracleAssociativeChoice: type = child(1); break;
    case ExprKind::OracleAssociativeIterator: type = operands.back(); break;
    case ExprKind::OracleIteratorQuery: {
      if (!e.oracleOrEmpty().iteratorRow || !e.oracleOrEmpty().iteratorRow->arityKnown || !e.query) break;
      const auto &input = c.model.at(e.query - 1);
      if (input.setOperation || input.projections.size() != e.oracleOrEmpty().iteratorRow->columns.size()) break;
      auto row = *e.oracleOrEmpty().iteratorRow;
      for (std::size_t column = 0; column < row.columns.size(); ++column) {
        tick(depth);
        auto field = projected(e.query, column, depth + 1);
        if (field.family != TypeFamily::Unknown) {
          row.columns[column].type = valueCategory(field);
          row.columns[column].sqlType = std::make_shared<const SqlType>(std::move(field));
        }
      }
      e.oracleMut().iteratorRow = std::make_shared<const TableDefinition>(std::move(row));
      break;
    }
    case ExprKind::DuckDbLambda:
      type = child(0);
      break;
    case ExprKind::Call: {
      inferCallExpression(q, e, operands, type);
      break;
    }
    case ExprKind::AggregateFilter:type=child(0);break;
    case ExprKind::Window:type=child(0);windowTypes(q,e);break;
  default: return false;
  }
  return true;
}

} // namespace type_inference_detail
} // namespace quesail::sql::compiler
