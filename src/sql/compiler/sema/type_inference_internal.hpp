#pragma once
#include <cstdint>
#include "stack_budget.hpp"
#include "doris_collections.hpp"
#include "clickhouse_arrays.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/null_comparison.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "db2_registers.hpp"
#include "firebird_context.hpp"
#include "firebird_temporal.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/qualified_interval.hpp"
#include "firebird_numeric.hpp"
#include "local_scope.hpp"
#include "mariadb_sequences.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "postgres_temporal_constraints.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include "sqlserver_syntax.hpp"
#include "sqlserver_type_methods.hpp"
#include "trino_types.hpp"
#include "conversion_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <tuple>


namespace quesail::sql::compiler {
namespace type_inference_detail {

enum class PgTypeCategory { Numeric, Text, Boolean, Bytes, DateTime, Interval };
std::optional<PgTypeCategory> knownPgCategory(const SqlType &type);
Nullability combined(const std::vector<SqlType> &types);
SqlType common(const std::vector<SqlType> &types);
bool cubridCollectionType(const SqlType &type);
bool cubridKnownScalar(const SqlType &type);
SqlType cubridCollectionResult(StructuredTypeKind kind, const std::vector<SqlType> &elements,
                               Nullability nullability, std::size_t maxDomains);
SqlType pgNumericLiteral(std::string_view spelling, bool negative = false,
                         SqlExtension extension = SqlExtension::None);
std::optional<SqlType> firebirdNumericArithmetic(std::string_view op, const SqlType &a, const SqlType &b,
                                                bool extended);
int tsqlNumericRank(const SqlType &type);
std::optional<std::pair<int,int>> tsqlDecimalShape(const SqlType &type, const ModelExpression &source);
ExprId resultArm(const ModelExpression &e, std::size_t index, std::size_t count);
SqlType tsqlBranchType(const ModelSelect &q, const ModelExpression &e, const std::vector<SqlType> &branches);
std::optional<SqlType> tsqlNumericArithmetic(const ModelSelect &q, const ModelExpression &e,
                                            const SqlType &a, const SqlType &b);
inline constexpr int mysqlMaxPrecision = 65;
inline constexpr int mysqlMaxScale = 30;
SqlType mysqlNumericLiteral(std::string_view spelling, bool negative = false);
SqlType mariaDbOracleConcatType(const std::vector<SqlType> &operands);
bool mysqlPredicateNumber(const ModelExpression &expr, const SqlType &type);
SqlType mysqlPredicateInteger(Nullability nullable);
bool mysqlArithmeticNumeric(const SqlType &type);
std::optional<int> mysqlDivisionIncrement(const LanguageOptions &options);
std::optional<std::pair<int,int>> mysqlExactShape(const ModelSelect &query,
                                                 ExprId id, const SqlType &type);
std::optional<SqlType> mysqlNumericArithmetic(const ModelSelect &query,
    const ModelExpression &expression, const SqlType &leftInput, const SqlType &rightInput,
    const LanguageOptions &options);
unsigned pgNumericRank(const SqlType &type);
SqlType pgNumericCommon(const std::vector<SqlType> &types);
bool pgUntyped(const SqlType &type);
bool pgJsonType(const SqlType &type);
bool pgTypeIsUnresolved(const SqlType &type);
bool pgKnownNonJson(const SqlType &type);
bool pgKnownNonText(const SqlType &type);
bool pgDifferentArrayElements(SqlType left, SqlType right);
bool cockroachAnnotationMismatch(const ModelExpression &input, SqlType actual, SqlType expected);
SqlType pgCommon(const std::vector<SqlType> &types);
bool pgUnknownLiteral(const SqlType &type);
bool pgRecursiveMismatch(const SqlType &seed, const SqlType &member);
bool nonJsonMySqlType(TypeFamily family);
std::string_view trimMySqlNumber(std::string_view text);
bool mySqlJsonDefaultFits(const ModelSelect &query, const ModelExpression &expression, const SqlType &type);
SqlType mySqlJsonCallType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                          const MySqlJsonFunction &fn, const std::vector<SqlType> &inputs);
SqlType sqlServerJsonScalarType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                                const SqlServerJsonScalar &fn, const std::vector<SqlType> &inputs);

class TypeInferenceEngine {
public:
  Compilation &c;
  std::vector<std::vector<unsigned char>> states;
  std::vector<std::vector<bool>> nullableTables;
  std::size_t startQuery_ = 0;
  std::size_t visits=0;
  std::map<std::uint32_t,std::shared_ptr<const SqlType>> localTypes;
  const SqlType *localType(std::uint32_t symbol) const {
    if (!symbol) return nullptr;
    if (c.names.localScope) return c.names.localScope->type(symbol);
    const auto found = localTypes.find(symbol);
    return found == localTypes.end() ? nullptr : found->second.get();
  }
  struct LambdaTypeSource {
    QueryId query;
    ExprId list, seed;
    bool index;
    bool columnName = false;
  };
  std::unordered_map<std::uint32_t, LambdaTypeSource> lambdaTypes;
  struct OracleIteratorTypeSource {
    QueryId query = 0;
    ExprId expression = 0;
    bool index = false;
    std::optional<SqlType> declared;
    std::shared_ptr<const TableDefinition> declaredRecord;
  };
  std::unordered_map<std::uint32_t, OracleIteratorTypeSource> oracleIteratorTypes;
  std::map<std::pair<QueryId, std::size_t>, SqlType> valuesTypes;
  std::map<std::pair<QueryId, std::size_t>, std::optional<std::vector<ColumnDefinition>>> trinoUnnestTypes;
  std::map<QueryId, std::size_t> firstExpandedStar;
  std::map<QueryId, SqlType> googleSqlValueTypes;
  std::map<std::pair<QueryId, std::size_t>, std::optional<std::vector<ColumnDefinition>>> sparkSourceTypes;
  std::map<std::tuple<QueryId,std::size_t,std::size_t>,SqlType> unpivotTypes;
  std::map<std::pair<QueryId,ExprId>, SqlType> arrayCastTypes;
  std::map<std::pair<QueryId,ExprId>,std::vector<std::size_t>> arrayShapes;
  std::map<std::string, std::optional<SqlType>, std::less<>> sqlServerXmlValueTypes;
  [[noreturn]] void limit(const char *text) {c.report(DiagnosticCode::ResourceLimit,{},text);throw CompilationAborted{};}
  void tick(std::size_t depth) {
    if((++visits & 255u)==0)checkStop(c);
    if(depth>std::min<std::size_t>(256,c.options.limits.nesting) || visits>std::min<std::size_t>(1000000,std::max<std::size_t>(1,c.options.limits.nodes))*16)
      limit("SQL type inference visit/depth limit exceeded");
  }
  TypeId intern(SqlType type) {
    try{return c.model.types.intern(std::move(type),c.options.limits.types);}
    catch(const std::length_error &e){limit(e.what());}
    catch(const std::invalid_argument &){return 0;} // Invalid optional external facts remain unknown.
  }
  void validate(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use,
                const ModelStatement &query) {
    const auto type = resolveDeclaredType(syntax, c.model.sourceProfile(query), use);
    if(!type.error.empty())c.report(DiagnosticCode::InvalidQueryShape,syntax.origin,type.error);
    intern(type.error.empty()?type.type:SqlType{});
  }
  std::optional<SqlType> sqlServerXmlValueType(const std::string &literal) {
    if (const auto found = sqlServerXmlValueTypes.find(literal); found != sqlServerXmlValueTypes.end())
      return found->second;
    const auto result = catalogTypeFromText(Dialect::SQLServer, literal);
    // Common return types repeat across projections. Bound the cache for
    // queries with many independently chosen type literals.
    if (sqlServerXmlValueTypes.size() < 64 && literal.size() < 256)
      sqlServerXmlValueTypes.emplace(literal, result);
    return result;
  }
  static bool oracleNumeric(ValueType kind) {
    return kind == ValueType::Integer || kind == ValueType::Decimal;
  }
  static bool oracleTemporal(const SqlType &arg) {
    return !arg.arrayDimensions && !arg.structured && arg.opaqueName.empty() &&
           (arg.family == TypeFamily::Date || arg.family == TypeFamily::Timestamp || arg.family == TypeFamily::Interval);
  }
  SqlType oracleNullFunction(const ModelSelect &q, const ModelExpression &e,
                             const std::vector<SqlType> &operands, bool compare);
  SqlType oracleExtremum(const ModelSelect &q, const ModelExpression &e,
                         const std::vector<SqlType> &operands);
  SqlType oracleDecode(const ModelSelect &q, const ModelExpression &e,
                       const std::vector<SqlType> &operands);
  void checkPostgresExtremum(const ModelSelect &q, const ModelExpression &e,
                             const std::vector<SqlType> &operands);
  SqlType postgresNullIf(const ModelSelect &q, const ModelExpression &e,
                         const std::vector<SqlType> &operands);
  SqlType mysqlBranchType(const ModelSelect &q, const ModelExpression &e,
                          const std::vector<SqlType> &arms);
  SqlType commonResult(const std::vector<SqlType> &types,
                       std::optional<SourceRange> conflict = {});
  SqlType trinoCommonTypes(const std::vector<SqlType> &types, std::size_t depth);
  static bool googleSqlDateLiteral(std::string_view text);
  bool googleSqlTimeLiteral(std::string_view text);
  bool googleSqlDecimalLiteral(std::string_view text, const SqlType &type);
  bool googleSqlCoercible(const ModelStatement &q, ExprId id,
                           const SqlType &input, const SqlType &target, std::size_t depth);
  bool googleSqlComparable(const SqlType &type, std::size_t depth = 0);
  SqlType googleSqlInUnnest(const ModelStatement &q, const ModelExpression &predicate,
                           const SqlType &subject, SqlType input);
  SqlType googleSqlArrayType(const ModelStatement &query, const ModelExpression &e,
                             const std::vector<SqlType> &elements);
  SqlType crateDbArrayType(const std::vector<SqlType> &elements);
  SqlType clickHouseTupleMember(const SqlType &receiver, std::size_t index);
  SqlType clickHouseMapFromArrays(const ModelStatement &q, const ModelExpression &call,
                                  const std::vector<SqlType> &inputs);
  SqlType clickHouseMapItems(const SqlType &map, bool keys);
  SqlType clickHouseNamedPath(ModelExpression &e, SqlType receiver);
  SqlType clickHouseTupleElement(const ModelStatement &q, ModelExpression &e,
                                const std::vector<SqlType> &operands);
  SqlType clickHouseSubscript(const ModelStatement &q, const ModelExpression &e,
                              const std::vector<SqlType> &operands);
  SqlType clickHouseArrayType(const ModelStatement &q, const ModelExpression &call,
                             const std::vector<SqlType> &operands, ClickHouseArrayResult result);
  SqlType arrayType(QueryId query,ExprId id,const ModelExpression &e,std::vector<SqlType> elements);
  void declarations(ModelStatement &q) {
    if(!q.ddl)return;
    auto column=[&](const auto &col){validate(col.type, TypeUse::Declaration, q);};
    for(const auto &col:q.ddl->definitions)column(col);
    for(const auto &action:q.ddl->actions) {
      if(action.column)column(*action.column);
      if(action.type)validate(*action.type, TypeUse::Declaration, q);
    }
    if(q.kind!=StatementKind::Create || q.ddl->object!=ObjectKind::Table || q.tables.empty() || !q.tables.front().pseudo || !q.tables.front().definition)return;
    auto definition=*q.tables.front().definition;
    for(std::size_t i=0;i<definition.columns.size() && i<q.ddl->definitions.size();++i) {
      const auto &syntax=q.ddl->definitions[i];
      const bool spanner = c.options.extension == SqlExtension::Spanner;
      const bool auroraDsql = c.options.extension == SqlExtension::AuroraDsql;
      const bool nativeType = spanner || auroraDsql || c.options.extension == SqlExtension::MariaDbOracle ||
          c.options.extension == SqlExtension::Redshift ||
          c.options.extension == SqlExtension::SpannerPostgres ||
          c.options.extension == SqlExtension::EdbAdvancedServer || c.dialect == Dialect::H2;
      auto column=declaredColumn(syntax, nativeType ? c.model.sourceProfile(q) : DialectProfile{c.dialect});
      auto type=*column.sqlType;
      for(const auto &key:q.ddl->constraints)if(!spanner && key.kind==ConstraintKind::PrimaryKey &&
          std::find(key.columns.begin(),key.columns.end(),syntax.name)!=key.columns.end()) {
        const bool rowid=c.dialect==Dialect::SQLite && key.columns.size()==1 && syntax.type.name.size()==1 &&
          asciiUpper(syntax.type.name[0])=="INTEGER" && syntax.type.arguments.empty() &&
          (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
        if(key.deferrable!=true && (c.dialect!=Dialect::SQLite || rowid))type.nullability=Nullability::NotNull;
        else if(c.dialect!=Dialect::SQLite && !column.nonNullKnown)type.nullability=Nullability::Unknown;
      }
      column.sqlType=std::make_shared<const SqlType>(std::move(type));
      definition.columns[i]=std::move(column);
    }
    q.tables.front().definition=std::make_shared<const TableDefinition>(std::move(definition));
  }
  void outerNullable(std::size_t query) {
    const auto &q=c.model.queries[query];auto &nullable=nullableTables[query];nullable.resize(q.tables.size());
    if (q.ext().postgresReturning) {
      const bool losesSource = q.kind == StatementKind::Merge &&
          std::any_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &branch) {
            return branch.match == MergeMatch::NotMatchedSource && branch.action != MergeAction::Nothing;
          });
      for (std::size_t i = 0; i < q.tables.size(); ++i) {
        const auto &table = q.tables[i];
        if (table.rowVersion) nullable[i] = dmlRowVersionMayBeMissing(q, *table.rowVersion);
        else if (losesSource && !table.pseudo && q.targetTable != i) nullable[i] = true;
      }
    }
    auto mark=[&](RelationId root) {
      std::vector<RelationId> work{root};std::set<RelationId> seen;
      while(!work.empty()) {
        tick(0);const auto id=work.back();work.pop_back();
        if(!id || id>q.relations.size() || !seen.insert(id).second)continue;
        const auto &r=q.relations[id-1];
        if(!r.left && !r.right){if(r.table<nullable.size())nullable[r.table]=true;}
        else {work.push_back(r.left);work.push_back(r.right);}
      }
    };
    for(const auto &r:q.relations) {
      if(r.join==JoinKind::Left || r.join==JoinKind::Full)mark(r.right);
      if(r.join==JoinKind::Right || r.join==JoinKind::Full)mark(r.left);
    }
  }
  SqlType projectedComposite(const ModelStatement &query, const ModelProjection &projection,
                             std::size_t column, std::size_t depth) {
    if (!projection.compositeFields || column >= projection.compositeFields->columns.size()) return {};
    const auto &whole = query.expressions.at(projection.expression);
    const auto &field = projection.compositeFields->columns[column];
    if (whole.kind == ExprKind::Star && !projection.trinoWildcardAliases.empty()) {
      if (column < projection.trinoWildcardColumns.size())
        return binding(projection.trinoWildcardColumns[column], depth + 1);
      return field.sqlType ? *field.sqlType : categoryType(field.type);
    }
    const auto &input = query.expressions.at(whole.operands.front());
    if (whole.kind == ExprKind::TrinoRowWildcard) {
      const auto row = expression(query.id, whole.operands.front(), depth + 1);
      if (row.structured && !row.arrayDimensions && row.structured->kind == StructuredTypeKind::Row &&
          column < row.structured->fields.size()) {
        auto field = row.structured->fields[column];
        if (row.nullability != Nullability::NotNull) field.nullability = Nullability::Nullable;
        return field;
      }
    } else if (input.kind == ExprKind::Row)
      return expression(query.id, input.operands.at(column), depth + 1);
    if (input.extraOrEmpty().rowBinding) {
      const auto &row = *input.extraOrEmpty().rowBinding;
      const auto *record = postgresCompositeDefinition(c.model, input, c.options);
      if (record && record->columns.size() == projection.compositeFields->columns.size())
        return binding({row.table, column, row.scope}, depth + 1);
    }
    return field.sqlType ? *field.sqlType : categoryType(field.type);
  }
  SqlType projected(QueryId query,std::size_t column,std::size_t depth);
  enum class OracleTypeGroup { Numeric, Character, DateTime, Interval, Binary };
  static std::optional<OracleTypeGroup> oracleTypeGroup(const SqlType &type) {
    if (type.arrayDimensions || !type.opaqueName.empty()) return {};
    switch (type.family) {
    case TypeFamily::Integer:case TypeFamily::Numeric:case TypeFamily::Decimal:case TypeFamily::Floating:
      return OracleTypeGroup::Numeric;
    case TypeFamily::Character:case TypeFamily::VarCharacter:case TypeFamily::String:
      return OracleTypeGroup::Character;
    case TypeFamily::Date:case TypeFamily::Time:case TypeFamily::Timestamp:
      return OracleTypeGroup::DateTime;
    case TypeFamily::Interval:return OracleTypeGroup::Interval;
    case TypeFamily::Binary:case TypeFamily::VarBinary:case TypeFamily::Bytes:
      return OracleTypeGroup::Binary;
    default:return {};
    }
  }
  SqlType unpivotCharacter() {
    auto type=catalogTypeFromText(c.dialect,"VARCHAR2(128)").value_or(SqlType{});
    type.length.reset();
    return type;
  }
  SqlType oracleUnpivotType(const std::vector<SqlType> &types,
                            const std::vector<SourceRange> &origins,bool label) {
    std::optional<OracleTypeGroup> group;
    bool unknown=false;
    for (std::size_t i=0;i<types.size();++i) {
      const auto &type=types[i];
      if (type.family==TypeFamily::Null) continue;
      const auto found=oracleTypeGroup(type);
      if (!found) unknown=true;
      else if (group && group!=found) {
        c.report(DiagnosticCode::InvalidQueryShape,origins[i],label?
            "corresponding UNPIVOT labels require compatible data types":
            "corresponding Oracle UNPIVOT measures require the same data type group");
        return {};
      } else group=found;
    }
    auto combinedType=common(types);
    if (unknown) return combinedType;
    if (group==OracleTypeGroup::Numeric) {
      const auto rank=[](const SqlType &type) {
        return type.family==TypeFamily::Floating?type.bits.value_or(32):0;
      };
      const auto widest=std::max_element(types.begin(),types.end(),[&](const auto &a,const auto &b) { return rank(a)<rank(b); });
      if (widest!=types.end() && rank(*widest)>0) combinedType=*widest;
      else if (label || combinedType.family!=TypeFamily::Decimal)
        combinedType=catalogTypeFromText(c.dialect,"NUMBER").value_or(SqlType{});
    } else if (group==OracleTypeGroup::Character && (label || combinedType.family==TypeFamily::Unknown)) {
      combinedType=unpivotCharacter();
      if (!label && std::all_of(types.begin(),types.end(),[](const auto &type) {
            return type.family==TypeFamily::Character || type.family==TypeFamily::Null;
          })) combinedType.family=TypeFamily::Character;
    } else if (!group && label && combinedType.family==TypeFamily::Null) {
      combinedType=unpivotCharacter();
    }
    combinedType.nullability=combined(types);
    return combinedType;
  }
  SqlType unpivotDescriptor(const ModelStatement &q,std::size_t tableIndex,std::size_t index,std::size_t depth) {
    const auto &table=q.tables.at(tableIndex);
    const auto &shape=*table.unpivot;
    if (c.dialect!=Dialect::Oracle) return {};
    auto [cached,fresh]=unpivotTypes.try_emplace({q.id,tableIndex,index});
    if (!fresh) return cached->second;
    std::vector<SqlType> types;
    std::vector<SourceRange> origins;
    for (const auto &input:shape.inputs) {
      tick(depth);
      if (input.labels.empty()) {
        auto type=categoryType(ValueType::String);
        type.nullability=Nullability::NotNull;
        types.push_back(std::move(type));
        origins.push_back(input.origin);
      } else {
        if (index>=input.labels.size()) return {};
        const auto id=input.labels[index];
        const auto &label=q.expressions.at(id);
        if (label.kind==ExprKind::Null || (label.kind==ExprKind::String && label.value.empty()))
          types.push_back(categoryType(ValueType::Null));
        else
          types.push_back(expression(q.id,id,depth+1));
        origins.push_back(label.origin);
      }
    }
    return cached->second=oracleUnpivotType(types,origins,true);
  }
  SqlType unpivotMeasure(const ModelStatement &q,std::size_t tableIndex,std::size_t index,std::size_t depth) {
    const auto &table=q.tables.at(tableIndex);
    const auto &shape=*table.unpivot;
    if (!table.unpivotInput || shape.inputOrdinals.size()!=shape.inputs.size() || shape.inputOrdinals.empty()) return {};
    auto [cached,fresh]=unpivotTypes.try_emplace({q.id,tableIndex,shape.descriptors.size()+index});
    if (!fresh) return cached->second;
    std::vector<SqlType> types;
    std::vector<SourceRange> origins;
    std::optional<SqlType> exact;
    bool reported=false;
    for (std::size_t i=0;i<shape.inputOrdinals.size();++i) {
      tick(depth);
      const auto ordinal=shape.inputOrdinals[i].at(index);
      const auto &column=table.unpivotInput->columns.at(ordinal);
      auto input=table.query?projected(table.query,ordinal,depth+1):SqlType{};
      const bool exactType=input.family!=TypeFamily::Unknown || column.sqlType;
      if (input.family==TypeFamily::Unknown) input=column.sqlType?*column.sqlType:categoryType(column.type);
      if (column.nonNullKnown) input.nullability=Nullability::NotNull;
      if (c.dialect==Dialect::SQLServer && exactType &&
          input.family!=TypeFamily::Unknown && input.family!=TypeFamily::Null) {
        auto signature=input;
        signature.nullability=Nullability::Unknown;
        if (!exact) exact=std::move(signature);
        else if (!reported && *exact!=signature) {
          c.report(DiagnosticCode::InvalidQueryShape,shape.inputs[i].origin,
                   "SQL Server UNPIVOT requires identical input column types");
          reported=true;
        }
      }
      types.push_back(std::move(input));
      origins.push_back(shape.inputs[i].origin);
    }
    if (c.dialect==Dialect::Oracle) return cached->second=oracleUnpivotType(types,origins,false);
    return cached->second=commonResult(types,shape.origin);
  }
  SqlType pivotInputType(const ModelTable &table,std::size_t ordinal,std::size_t depth) {
    if (table.query) {
      auto type=projected(table.query,ordinal,depth+1);
      if (type.family!=TypeFamily::Unknown) return type;
    }
    if (!table.pivotInput || ordinal>=table.pivotInput->columns.size()) return {};
    const auto &column=table.pivotInput->columns[ordinal];
    return column.sqlType?*column.sqlType:categoryType(column.type);
  }
  void finalizePostgresPivot(const ModelStatement &query,ModelTable &table);
  SqlType h2UnnestElement(QueryId query, ExprId argument, std::size_t depth) {
    auto type = expression(query, argument, depth + 1);
    if (type.arrayDimensions) {
      --type.arrayDimensions;
    } else if (type.opaqueName.empty() || asciiUpper(type.opaqueName.back()) != "JSON") {
      const auto original = type.family;
      type = {};
      if (original != TypeFamily::Unknown) type.family = TypeFamily::Null;
    }
    type.nullability = Nullability::Nullable;
    return type;
  }

  const std::optional<std::vector<ColumnDefinition>> &trinoUnnestColumns(const ModelStatement &query,
      std::size_t table, std::size_t depth) {
    const auto key = std::make_pair(query.id, table);
    if (const auto found = trinoUnnestTypes.find(key); found != trinoUnnestTypes.end()) return found->second;
    const auto &function = *query.tables.at(table).trinoUnnest;
    std::vector<ColumnDefinition> columns;
    bool known = true;
    for (const auto argument : function.syntax.arguments) {
      tick(depth);
      const auto type = expression(query.id, argument, depth + 1);
      auto fields = trinoUnnestFields(type);
      if (fields.empty()) {
        known = false;
        if (type.family != TypeFamily::Unknown || type.structured || !type.opaqueName.empty())
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(argument).origin,
                   "Trino UNNEST requires ARRAY or MAP arguments");
      } else if (known) {
        if (fields.size() > c.options.limits.columnsPerQuery - columns.size())
          limit("Trino UNNEST output column limit exceeded");
        columns.insert(columns.end(), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
      }
    }
    if (!known) return trinoUnnestTypes.emplace(key, std::nullopt).first->second;
    if (function.syntax.withOrdinality) {
      if (columns.size() == c.options.limits.columnsPerQuery) limit("Trino UNNEST output column limit exceeded");
      columns.push_back({{}, ValueType::Integer, std::make_shared<const SqlType>(trinoOrdinalityType())});
    }
    return trinoUnnestTypes.emplace(key, std::move(columns)).first->second;
  }

  std::optional<SqlType> mergeGoogleSqlValues(const ModelStatement &q, SqlType left, const SqlType &right,
                                               std::size_t depth) {
    tick(depth);
    const auto nullability = combined({left, right});
    if (left.family == TypeFamily::Null ||
        (left.family == TypeFamily::Unknown && !left.structured && left.opaqueName.empty()))
      left = right;
    else if (right.family != TypeFamily::Null &&
             (right.family != TypeFamily::Unknown || right.structured || !right.opaqueName.empty())) {
      if (left.arrayDimensions == right.arrayDimensions && left.structured && right.structured &&
          left.structured->fields.size() == right.structured->fields.size()) {
        auto unionRow = std::make_shared<StructuredSqlType>(*left.structured);
        for (std::size_t i = 0; i < unionRow->fields.size(); ++i) {
          auto field = mergeGoogleSqlValues(q, unionRow->fields[i], right.structured->fields[i], depth + 1);
          if (!field) return {};
          unionRow->fields[i] = std::move(*field);
        }
        left.structured = std::move(unionRow);
      } else if (googleSqlCoercible(q, 0, left, right, depth + 1)) {
        left = right;
      } else if (!googleSqlCoercible(q, 0, right, left, depth + 1)) {
        return {};
      }
    }
    left.nullability = nullability;
    return left;
  }

  const SqlType &googleSqlValueType(const ModelStatement &q, std::size_t depth) {
    tick(depth);
    auto [cached, fresh] = googleSqlValueTypes.try_emplace(q.id);
    if (!fresh) return cached->second;
    if (q.setOperation) {
      const auto &set = *q.setOperation;
      const auto left = googleSqlValueType(c.model.queries.at(set.left - 1), depth + 1);
      const auto &right = googleSqlValueType(c.model.queries.at(set.right - 1), depth + 1);
      if (auto combined = mergeGoogleSqlValues(q, left, right, depth + 1))
        cached->second = std::move(*combined);
      else
        c.report(DiagnosticCode::InvalidQueryShape, set.origin, "GoogleSQL value-table set operands have incompatible types");
      return cached->second;
    }
    const auto &value = *q.ext().googleSqlValueTable;
    if (!value.arityKnown) return cached->second;
    const auto fieldType = [&](const ModelGoogleSqlValueTable::Field &field) {
      if (field.expression) return expression(q.id, field.expression, depth + 1);
      if (field.bindings.size() == 1) return binding(field.bindings.front(), depth + 1);
      std::vector<SqlType> types;
      for (const auto &reference : field.bindings)
        types.push_back(binding(reference, depth + 1));
      return commonResult(types);
    };
    if (value.syntax.mode == GoogleSqlSelectAs::Value) {
      if (value.fields.size() == 1) cached->second = fieldType(value.fields.front());
      return cached->second;
    }
    auto row = std::make_shared<StructuredSqlType>();
    row->kind = StructuredTypeKind::Row;
    for (const auto &field : value.fields) {
      tick(depth);
      row->names.push_back(field.name);
      row->fields.push_back(fieldType(field));
    }
    cached->second.structured = std::move(row);
    cached->second.nullability = Nullability::NotNull;
    return cached->second;
  }

  SqlType googleSqlValueColumn(const ModelStatement &q, std::size_t column, std::size_t depth) {
    const auto &value = googleSqlValueType(q, depth + 1);
    if (value.structured && !value.arrayDimensions) {
      if (column >= value.structured->fields.size()) return {};
      auto field = value.structured->fields[column];
      if (value.nullability == Nullability::Nullable) field.nullability = Nullability::Nullable;
      return field;
    }
    return column == 0 ? value : SqlType{};
  }

  SqlType googleSqlUnnestElement(const ModelStatement &q, const ModelGoogleSqlUnnest &source, std::size_t depth) {
    auto input = expression(q.id, source.syntax.expression, depth + 1);
    if (input.arrayDimensions != 1) return {};
    --input.arrayDimensions;
    input.nullability = Nullability::Nullable;
    return input;
  }

  const std::optional<std::vector<ColumnDefinition>> &sparkSourceColumns(
      const ModelStatement &query, std::size_t table, std::size_t depth) {
    const auto key = std::make_pair(query.id, table);
    auto [cached, fresh] = sparkSourceTypes.try_emplace(key);
    if (!fresh) return cached->second;
    const auto &view = query.tables.at(table).sparkGenerator->syntax;
    if (view.kind == SparkGeneratorKind::Custom) return cached->second;
    std::vector<SqlType> arguments;
    arguments.reserve(view.arguments.size());
    for (const auto argument : view.arguments) arguments.push_back(expression(query.id, argument, depth + 1));
    cached->second = sparkGeneratorColumns(query, view, arguments, c.options.extension, &c);
    return cached->second;
  }

  SqlType binding(const ColumnBinding &binding,std::size_t depth);
  void recursiveTypes(const ModelStatement &q);
  void windowTypes(const ModelStatement &q,const ModelExpression &e);
  bool definitelyNonCollatable(const SqlType &type) const {
    const auto family = type.family;
    return type.opaqueName.empty() && family != TypeFamily::Unknown && family != TypeFamily::Null &&
           family != TypeFamily::String && family != TypeFamily::Character && family != TypeFamily::VarCharacter;
  }
  SqlType timeZoneType(const ModelStatement &query, const ModelExpression &call,
                       const std::vector<SqlType> &operands);
  SqlType mySqlUtcCastType(const ModelStatement &query, const ModelExpression &call, const SqlType &input);
  std::string mySqlLiteralCharset(const ModelExpression &e) const {
    auto charset = mySqlLiteralCharacterSet(e.mysqlOrEmpty().literalIntroducer);
    if (charset == "utf8mb3" && c.dialect == Dialect::TiDB) charset = "utf8";
    return charset;
  }
  SqlType firebirdEncodedLiteral(const ModelExpression &literal);
  SqlType postgresRandom(const ModelStatement &query, const ModelExpression &call,
                        std::string_view name, const std::vector<SqlType> &inputs);
  SqlType postgresOverlapOrContainment(const ModelStatement &query, const ModelExpression &e,
                                     const std::vector<SqlType> &inputs);
  bool requireJsonFeature(SqlFeature feature, SourceRange origin, const char *featureName, const char *version);
  void checkPostgresVectorLiteral(SqlType &type, const std::string &value, SourceRange origin);
  SqlType postgresDistanceType(const ModelStatement &q, const ModelExpression &e, PostgresDistance op,
                               const std::vector<SqlType> &inputs);
  void checkAlloyDbVectorLiteral(SqlType &type, const std::string &value, SourceRange origin);
  SqlType postgresJsonBinary(const ModelStatement &query, const ModelExpression &e,
                             PostgresJsonOperator op, const std::vector<SqlType> &inputs);
  SqlType trinoRowField(SqlType receiver, const std::string &field, SourceRange origin);
  SqlType trinoSubscript(const ModelStatement &query, const ModelExpression &expression, SqlType receiver);
  // A conversion target is an input suggestion for the parameter editor,
  // not proof of the value supplied by the caller. Never put this fact
  // into sqlType or let it participate in overload or nullability checks.
  void dorisCastParameters(ModelStatement &q, ExprId root, const SqlType &target, std::size_t depth);
  SqlType expression(QueryId query, ExprId id, std::size_t depth);
  void inferCallExpression(const ModelStatement &q, ModelExpression &e,
                           std::vector<SqlType> &operands, SqlType &type);
  static const SqlType *preparedParameterType(const ModelStatement &query, const ModelExpression &value) {
    const auto &parameters = query.context.postgresPreparedParameters;
    if (!parameters) return nullptr;
    const auto ordinal = postgresParameterOrdinal(value.value);
    if (!ordinal || *ordinal > parameters->size()) return nullptr;
    const auto &type = parameters->at(*ordinal - 1);
    return pgTypeIsUnresolved(type) ? nullptr : &type;
  }
  bool parameterTypes();
  void validateSnowflakeFlatten(const ModelStatement &query);
  void validateSqlServerXmlContextNodes(const ModelSelect &query);
  explicit TypeInferenceEngine(Compilation &context):c(context),states(c.model.queries.size()),nullableTables(c.model.queries.size()){}
  void validateCubridCollectionWrites(const ModelStatement &q);
  bool inferExpressionTail(QueryId query, ExprId id, ModelStatement &q, ModelExpression &e, std::vector<SqlType> &operands, SqlType &type, std::size_t depth);
  void run(const std::vector<QueryId> &bindingOrder, std::size_t startQuery = 0, std::size_t startBinding = 0);
};
} // namespace type_inference_detail
} // namespace quesail::sql::compiler
