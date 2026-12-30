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
  SqlType projected(QueryId query,std::size_t column,std::size_t depth) {
    if(!query || query>c.model.queries.size())return {};
    const auto &q=c.model.queries[query-1];
    if (q.ext().sqlServerOutput && q.ext().sqlServerOutput->mode != SqlServerOutputMode::Browse)
      return column == 0 ? sqlServerSerializedType(*q.ext().sqlServerOutput) : SqlType{};
    const auto &fields=q.kind==StatementKind::Select?q.projections:q.returning;
    if (q.hasCompositeExpansion) {
      for (const auto &projection : fields) {
        const auto &item = q.expressions.at(projection.expression);
        if (const auto &shape = projection.compositeFields) {
          if (column < shape->columns.size() && shape->arityKnown)
            return projectedComposite(q, projection, column, depth);
          if (!shape->arityKnown) return {};
          column -= shape->columns.size();
        } else if (item.kind == ExprKind::Star) {
          return {};
        } else if (column-- == 0) {
          return expression(query, projection.expression, depth + 1);
        }
      }
      return {};
    }
    if(column>=fields.size())return {};
    if (((c.dialect == Dialect::PostgreSQL && c.options.extension == SqlExtension::None) ||
         isDorisGrammar(c.options.extension)) && q.kind == StatementKind::Select) {
      // An ordinal at or after a star isn't a projection index. Defer
      // to the expanded relation descriptor instead of typing it from a
      // later, unrelated expression. Cache the boundary for wide queries.
      auto [first, inserted] = firstExpandedStar.emplace(query, 0);
      if (inserted) {
        for (const auto &field : fields) {
          tick(depth);
          if (q.expressions.at(field.expression).kind == ExprKind::Star) break;
          ++first->second;
        }
      }
      if (column >= first->second) return {};
    }
    // An expanded star can shift later expression ordinals. Its bound
    // definition supplies the column's type when this is a returning shape.
    if (q.expressions.at(fields[column].expression).kind==ExprKind::Star ||
        (q.kind!=StatementKind::Select && std::any_of(fields.begin(),fields.end(),[&](const auto &field) {
          return q.expressions.at(field.expression).kind==ExprKind::Star;
        }))) return {};
    return expression(query,fields[column].expression,depth+1);
  }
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
  void finalizePostgresPivot(const ModelStatement &query,ModelTable &table) {
    const auto &shape=*table.pivot;
    if (!table.definition || !table.definition->complete || shape.axisOrdinals.empty()) return;
    std::vector<SqlType> axes;
    for (auto ordinal:shape.axisOrdinals) {
      tick(0);
      axes.push_back(pivotInputType(table,ordinal,0));
    }
    for (const auto &bucket:shape.buckets) {
      for (std::size_t i=0;i<bucket.values.size();++i) {
        tick(0);
        const auto axis=knownPgCategory(axes.at(i));
        const auto &constant=query.expressions.at(bucket.values[i]);
        const auto category=knownPgCategory(c.model.types.get(constant.sqlType));
        if (axis && category && axis!=category)
          c.report(DiagnosticCode::InvalidQueryShape,constant.origin,
                   "PIVOT bucket type is incompatible with its axis");
      }
    }
    const auto argument=shape.argumentOrdinal?pivotInputType(table,*shape.argumentOrdinal,0):SqlType{};
    auto result=resolveAggregateType(c.dialect,shape.aggregate,argument);
    if (!result.error.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape,shape.argumentOrigin,result.error);
      return;
    }
    auto definition=*table.definition;
    const auto type=std::make_shared<const SqlType>(std::move(result.type));
    for (std::size_t i=shape.groupingOrdinals.size();i<definition.columns.size();++i) {
      tick(0);
      auto &column=definition.columns[i];
      column.type=valueCategory(*type);
      column.sqlType=type;
    }
    table.definition=std::make_shared<const TableDefinition>(std::move(definition));
    if (table.query && table.pivotInput) {
      auto input=*table.pivotInput;
      const auto set=[&](std::size_t ordinal,const SqlType &value) {
        auto &column=input.columns.at(ordinal);
        if (value.family==TypeFamily::Unknown) return;
        column.type=valueCategory(value);
        column.sqlType=std::make_shared<const SqlType>(value);
      };
      for (std::size_t i=0;i<axes.size();++i)
        set(shape.axisOrdinals[i],axes[i]);
      if (shape.argumentOrdinal) set(*shape.argumentOrdinal,argument);
      table.pivotInput=std::make_shared<const TableDefinition>(std::move(input));
    }
  }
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

  SqlType binding(const ColumnBinding &binding,std::size_t depth) {
    if(!binding.scope || binding.scope>c.model.queries.size())return {};
    const auto &q=c.model.queries[binding.scope-1];
    if(binding.table>=q.tables.size())return {};
    const auto &table=q.tables[binding.table];SqlType type;
    if (table.sparkGenerator && table.sparkGenerator->syntax.kind != SparkGeneratorKind::Custom) {
      const auto &columns = sparkSourceColumns(q, binding.table, depth);
      if (columns && binding.column < columns->size()) {
        type = *columns->at(binding.column).sqlType;
        if (nullableTables[q.id - 1][binding.table]) type.nullability = Nullability::Nullable;
        return type;
      }
    }
    if (const auto &source = table.googleSqlUnnest) {
      if (source->offsetColumn == binding.column) {
        type = categoryType(ValueType::Integer, Nullability::NotNull);
        type.bits = 64;
        type.unsignedInteger = false;
      } else {
        type = googleSqlUnnestElement(q, *source, depth);
        if (source->structElement && type.structured && binding.column < type.structured->fields.size()) {
          auto field = type.structured->fields[binding.column];
          field.nullability = Nullability::Nullable;
          type = std::move(field);
        }
      }
      if (nullableTables[q.id - 1][binding.table]) type.nullability = Nullability::Nullable;
      return type;
    }
    if (table.trinoUnnest) {
      const auto &columns = trinoUnnestColumns(q, binding.table, depth);
      if (columns && binding.column < columns->size()) return *columns->at(binding.column).sqlType;
    }
    if (const auto &function = table.h2RowFunction;
        function && function->kind == H2RowFunctionKind::Unnest && binding.column < function->arguments.size())
      return h2UnnestElement(q.id, function->arguments[binding.column], depth);
    if (const auto &function = table.postgresTableFunction;
        function && !function->arrayOutputArguments.empty()) {
      const auto field = std::lower_bound(function->arrayOutputArguments.begin(), function->arrayOutputArguments.end(),
          binding.column, [](const auto &item, auto ordinal) { return item.first < ordinal; });
      if (field != function->arrayOutputArguments.end() && field->first == binding.column) {
        type = expression(q.id, field->second, depth + 1);
        if (type.arrayDimensions) type.arrayDimensions = 0;
        else type = {};
        type.nullability = Nullability::Nullable;
      }
    }
    if (const auto &function = table.postgresTableFunction;
        function && function->withOrdinality && table.definition && !table.definition->columns.empty() &&
        binding.column == table.definition->columns.size() - 1 && table.definition->columns.back().sqlType) {
      type = *table.definition->columns.back().sqlType;
    } else if(q.valuesQuery && binding.table==0) {
      const auto key=std::make_pair(binding.scope,binding.column);
      if(auto known=valuesTypes.find(key);known!=valuesTypes.end())type=known->second;
      else {
        std::vector<SqlType> cells;
        std::optional<PgTypeCategory> category;
        bool incompatible=false;
        for(const auto &row:q.rows) {
          tick(depth);
          if(binding.column>=row.size())continue;
          cells.push_back(expression(q.id,row[binding.column],depth+1));
          if(c.dialect!=Dialect::PostgreSQL || incompatible)continue;
          if(const auto observed=knownPgCategory(cells.back())) {
            if(category && category!=observed) {
              c.report(DiagnosticCode::InvalidQueryShape,q.expressions[row[binding.column]].origin,
                       "VALUES column combines incompatible PostgreSQL type categories");
              incompatible=true;
            }
            category=observed;
          }
        }
        type=commonResult(cells);
        valuesTypes.emplace(key,type);
      }
    } else if(q.setOperation && binding.table==0 && q.ext().googleSqlValueTable) {
      type = googleSqlValueColumn(q, binding.column, depth);
    } else if(q.setOperation && binding.table==0) {
      type=projected(q.setOperation->left,binding.column,depth);
      if (!q.setOperation->recursive) {
        auto right = projected(q.setOperation->right, binding.column, depth);
        if (c.dialect == Dialect::Oracle) {
          const auto leftGroup = oracleTypeGroup(type), rightGroup = oracleTypeGroup(right);
          if (leftGroup && rightGroup && leftGroup != rightGroup)
            c.report(DiagnosticCode::InvalidQueryShape, q.setOperation->origin,
                     "corresponding Oracle set operands must belong to the same data type group");
        }
        type = commonResult({std::move(type), std::move(right)}, q.setOperation->origin);
      }
    }
    else if (table.unpivot) {
      const auto &unpivot=*table.unpivot;
      if (table.query && binding.column<unpivot.retainedOrdinals.size())
        type=projected(table.query,unpivot.retainedOrdinals[binding.column],depth);
      else if (binding.column>=unpivot.retainedOrdinals.size()) {
        const auto generated=binding.column-unpivot.retainedOrdinals.size();
        if (generated<unpivot.descriptors.size()) type=unpivotDescriptor(q,binding.table,generated,depth);
        else if (generated<unpivot.descriptors.size()+unpivot.measures.size())
          type=unpivotMeasure(q,binding.table,generated-unpivot.descriptors.size(),depth);
      }
    } else if (table.query && table.pivot) {
      const auto &pivot = *table.pivot;
      if (binding.column < pivot.groupingOrdinals.size())
        type = projected(table.query, pivot.groupingOrdinals[binding.column], depth);
      else if (pivot.argumentOrdinal)
        type = resolveAggregateType(c.dialect, pivot.aggregate,
                                    projected(table.query, *pivot.argumentOrdinal, depth)).type;
    } else if (table.ordinalityColumn && binding.column==1 && table.definition &&
               table.definition->columns.size()==2 && table.definition->columns.back().sqlType) {
      type=*table.definition->columns.back().sqlType;
    } else if (table.query && c.model.queries.at(table.query - 1).ext().googleSqlValueTable) {
      type = googleSqlValueColumn(c.model.queries.at(table.query - 1), binding.column, depth);
    } else if(table.query)type=projected(table.query,binding.column,depth);
    if (c.dialect == Dialect::PostgreSQL && c.options.extension == SqlExtension::None &&
        (table.workingTableOf || (q.setOperation && q.setOperation->recursive)) && pgUnknownLiteral(type))
      type = pgCommon({type});
    const bool typedDynamicValue = type.flavor == "redshift-super" || type.flavor == "snowflake-semi-structured" ||
        (isDorisGrammar(c.options.extension) && (type.structured || type.arrayDimensions || !type.opaqueName.empty()));
    if(type.family==TypeFamily::Unknown && !typedDynamicValue && table.definition && binding.column<table.definition->columns.size()) {
      const auto &column=table.definition->columns[binding.column];
      type=column.sqlType?*column.sqlType:categoryType(column.type);
      if (table.h2RowFunction) type.nullability = Nullability::Nullable;
      else if(!q.catalogChecked)type.nullability=Nullability::Unknown;
      else if (column.nonNullKnown || (c.options.extension != SqlExtension::Spanner && table.definition->primaryKeyKnown &&
               std::find(table.definition->primaryKey.begin(), table.definition->primaryKey.end(), column.name) !=
                   table.definition->primaryKey.end())) type.nullability = Nullability::NotNull;
    }
    const bool mergeOutputNullable=c.dialect==Dialect::SQLServer && q.kind==StatementKind::Merge &&
        (table.pseudo || (q.targetTable!=binding.table &&
         std::any_of(q.mergeClauses.begin(),q.mergeClauses.end(),[](const auto &branch) {
           return branch.match==MergeMatch::NotMatchedSource;
         })));
    if (table.unpivot && table.definition && binding.column>=table.unpivot->retainedOrdinals.size() &&
        binding.column<table.definition->columns.size())
      type.nullability=table.definition->columns[binding.column].nonNullKnown || type.nullability==Nullability::NotNull?
          Nullability::NotNull:Nullability::Nullable;
    if(nullableTables[binding.scope-1][binding.table] || table.workingTableOf || mergeOutputNullable ||
       (q.setOperation && q.setOperation->recursive))
      type.nullability=Nullability::Nullable;
    return type;
  }
  void recursiveTypes(const ModelStatement &q) {
    if (c.dialect != Dialect::PostgreSQL || !q.setOperation || !q.setOperation->recursive)
      return;
    const auto &seed = c.model.queries.at(q.setOperation->left - 1);
    const auto &member = c.model.queries.at(q.setOperation->right - 1);
    const auto hasStar = [](const ModelStatement &arm) {
      return std::any_of(arm.projections.begin(), arm.projections.end(), [&](const auto &projection) {
        return arm.expressions.at(projection.expression).kind == ExprKind::Star;
      });
    };
    if (seed.hasCompositeExpansion || member.hasCompositeExpansion ||
        seed.projections.size() != member.projections.size() || hasStar(seed) || hasStar(member))
      return;
    for (std::size_t i = 0; i < seed.projections.size(); ++i) {
      tick(0);
      const auto initial = projected(seed.id, i, 0);
      const auto recursive = projected(member.id, i, 0);
      if (c.options.extension == SqlExtension::None) {
        const auto &left = seed.expressions.at(seed.projections[i].expression);
        const auto &right = member.expressions.at(member.projections[i].expression);
        if (pgRecursiveMismatch(initial, recursive))
          c.report(DiagnosticCode::InvalidQueryShape, left.origin,
                   "recursive CTE column " + std::to_string(i + 1) +
                   " changes its PostgreSQL type; cast the non-recursive term to the result type");
        else if (left.kind == ExprKind::Collate && right.kind == ExprKind::Collate &&
                 !left.name.empty() && !right.name.empty() && left.name.back() != right.name.back())
          c.report(DiagnosticCode::InvalidQueryShape, right.origin,
                   "recursive CTE column " + std::to_string(i + 1) +
                   " specifies conflicting collations");
        continue;
      }
      const auto initialRank = pgNumericRank(initial);
      const auto recursiveRank = pgNumericRank(recursive);
      if (!initialRank || !recursiveRank)
        continue;
      const auto overall = commonResult({initial, recursive});
      if (initialRank != pgNumericRank(overall) || initial.precision != overall.precision ||
          initial.scale != overall.scale) {
        c.report(DiagnosticCode::InvalidQueryShape,
                 seed.expressions.at(seed.projections[i].expression).origin,
                 "recursive CTE column " + std::to_string(i + 1) +
                 " changes its PostgreSQL numeric type; cast the non-recursive term to the result type");
      }
    }
  }
  void windowTypes(const ModelStatement &q,const ModelExpression &e) {
    if(!e.extraOrEmpty().window)return;
    if (c.options.extension == SqlExtension::ClickHouse && !e.operands.empty()) {
      const auto &call = q.expressions.at(e.operands.front());
      if (call.kind == ExprKind::Call && call.argumentCount() &&
          q.expressions.at(call.operands.front()).duckDbOrEmpty().lambda)
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "ClickHouse array lambdas cannot use OVER");
    }
    const auto &spec=*e.extraOrEmpty().window;const auto first=1+spec.partitions+spec.ordering.size();
    auto known=[&](ExprId id)->const SqlType&{return c.model.types.get(q.expressions.at(id).sqlType);};
    const auto temporal=[](TypeFamily f){return f==TypeFamily::Date || f==TypeFamily::Time || f==TypeFamily::Timestamp;};
    const auto numeric=[](TypeFamily f){return f==TypeFamily::Integer || f==TypeFamily::Decimal || f==TypeFamily::Floating || f==TypeFamily::Numeric;};
    for(std::size_t i=first;i<e.operands.size();++i) {
      tick(0);const auto &offset=known(e.operands[i]);const auto &value=q.expressions.at(e.operands[i]);
      auto report=[&](const char *message){c.report(DiagnosticCode::InvalidQueryShape,value.origin,message);};
      if(value.kind==ExprKind::Null)report("window frame offset must not be NULL");
      if(spec.frameUnit=="ROWS" || spec.frameUnit=="GROUPS") {
        if(offset.family==TypeFamily::Interval || temporal(offset.family) || (offset.family==TypeFamily::Boolean && (c.dialect==Dialect::PostgreSQL || c.dialect==Dialect::SQLServer)) || offset.arrayDimensions)
          report("ROWS / GROUPS offset requires a numeric value coercible to the native row-count type");
      }
      if(spec.frameUnit!="RANGE" || spec.ordering.size()!=1 ||
          (c.dialect!=Dialect::PostgreSQL && c.dialect!=Dialect::MySQL && c.dialect!=Dialect::MariaDB))continue;
      const auto &order=known(e.operands.at(1+spec.partitions));
      if (c.dialect==Dialect::MariaDB) {
        if (temporal(order.family))
          report("MariaDB RANGE with an offset requires numeric ordering");
        else if (offset.family!=TypeFamily::Interval && offset.family!=TypeFamily::Unknown &&
                 offset.family!=TypeFamily::Null && !numeric(offset.family))
          report("MariaDB RANGE requires a numeric offset");
        continue;
      }
      if(temporal(order.family) && offset.family!=TypeFamily::Unknown && offset.family!=TypeFamily::Null && offset.family!=TypeFamily::Interval)
        report("temporal RANGE ordering requires an interval offset in this dialect");
      else if(numeric(order.family) && offset.family!=TypeFamily::Unknown && offset.family!=TypeFamily::Null && !numeric(offset.family))
        report("numeric RANGE ordering requires a compatible numeric offset");
    }
  }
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
  bool parameterTypes() {
    if (c.dialect != Dialect::PostgreSQL || c.names.environment != SemanticEnvironment::Sql)
      return false;
    bool changed = false;
    struct Evidence {
      SqlType type;
      bool conflicting = false;
    };
    static constexpr std::string_view comparisons[] = {
        "=", "<>", "!=", "<", "<=", ">", ">=", "IS DISTINCT FROM", "IS NOT DISTINCT FROM"};
    const auto parameter = [](const ModelExpression &e) {
      return e.kind == ExprKind::Parameter && !e.localSymbol &&
             !e.value.empty() && e.value.front() == '$';
    };
    const auto boolean = categoryType(ValueType::Boolean);
    const auto text = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
    const auto integer = pgNumericLiteral("0");
    const auto bigint = pgNumericLiteral("2147483648");
    SqlType percentage;
    percentage.family = TypeFamily::Floating;
    percentage.bits = 64;
    // Lowering reserves a root before visiting its subqueries, so contiguous
    // query IDs between roots belong to one SQL statement's parameter scope.
    for (std::size_t root = 0; root < c.model.roots.size(); ++root) {
      const auto first = c.model.roots[root] - 1;
      const auto end = root + 1 == c.model.roots.size() ?
          c.model.queries.size() : c.model.roots[root + 1] - 1;
      if (end <= startQuery_) continue;
      std::map<std::string_view, Evidence> candidates;
      for (auto index = std::size_t(first); index < end; ++index) {
        const auto &q = c.model.queries[index];
        const auto typeOf = [&](ExprId id) -> const SqlType & {
          return c.model.types.get(q.expressions.at(id).sqlType);
        };
        const auto observe = [&](const ModelStatement &owner, ExprId id, const SqlType &expectedType) {
          if (!id || id >= owner.expressions.size() || !parameter(owner.expressions[id]) ||
              preparedParameterType(owner, owner.expressions[id])) return;
          auto scalarType = expectedType;
          scalarType.arrayDimensions = 0;
          const bool vectorOperand = (c.options.extension == SqlExtension::None &&
                  postgresVectorKind(scalarType) != PostgresVectorKind::None) ||
              (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVector(scalarType)) ||
              (c.options.extension == SqlExtension::CockroachDb && postgresNativeType(scalarType, "vector"));
          const bool uuid = c.options.extension == SqlExtension::CockroachDb && postgresNativeType(scalarType, "uuid");
          if (!vectorOperand && !uuid && !knownPgCategory(scalarType) && !pgJsonType(scalarType)) return;
          const auto &e = owner.expressions[id];
          auto expected = expectedType;
          // A PostgreSQL parameter identity is a base type OID. Declared
          // modifiers and mandatory nullability belong to its enclosing use.
          expected.nullability = Nullability::Unknown;
          expected.precision.reset();
          expected.scale.reset();
          expected.length.reset();
          if (vectorOperand) expected.opaqueArguments.clear();
          expected.collation.clear();
          if (expected.family == TypeFamily::Decimal) expected.unsignedInteger = false;
          if (expected.arrayDimensions) expected.arrayDimensions = 1;
          auto [found, fresh] = candidates.emplace(e.value, Evidence{expected});
          if (!fresh && found->second.type != expected) found->second.conflicting = true;
        };
        const auto here = [&](ExprId id, const SqlType &expected) { observe(q, id, expected); };
        bool localParameters = false;
        for (const auto &e : q.expressions) {
          tick(0);
          localParameters |= parameter(e);
          const auto &args = e.operands;
          if (args.size() == 1 && (e.kind == ExprKind::Cast || e.kind == ExprKind::TypeAnnotation)) {
            here(args.front(), c.model.types.get(e.sqlType));
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     (c.options.extension == SqlExtension::None || c.options.extension == SqlExtension::CockroachDb) &&
                     postgresDistanceOperator(c.model.sourceProfile(q), e.value) != PostgresDistance::None) {
            const bool bits = postgresDistanceOperator(c.model.sourceProfile(q), e.value) == PostgresDistance::BitVector;
            const auto inferOther = [&](ExprId operand, ExprId other) {
              const auto &type = typeOf(operand);
              const auto kind = postgresVectorKind(type);
              if (kind != PostgresVectorKind::None && bits == (kind == PostgresVectorKind::Bit)) here(other, type);
            };
            inferOther(args.front(), args.back());
            inferOther(args.back(), args.front());
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     c.options.extension == SqlExtension::AlloyDb && isAlloyDbVectorDistance(e.value)) {
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            if (isAlloyDbVector(left)) here(args.back(), left);
            if (isAlloyDbVector(right)) here(args.front(), right);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 && c.options.extension == SqlExtension::None &&
                     (e.value == "&&" || e.value == "@>" || e.value == "<@") &&
                     (typeOf(args.front()).arrayDimensions || typeOf(args.back()).arrayDimensions)) {
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            if (left.arrayDimensions) here(args.back(), left);
            if (right.arrayDimensions) here(args.front(), right);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonOperators) &&
                     postgresJsonOperator(e.value)) {
            using Operand = PostgresOperatorOperand;
            const auto op = *postgresJsonOperator(e.value);
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            const bool json = postgresNativeType(left, "json"), jsonb = postgresNativeType(left, "jsonb");
            if (jsonb || (json && (op.result == PostgresOperatorResult::Text ||
                                   op.result == PostgresOperatorResult::Document))) {
              SqlType expected;
              if (op.right == Operand::Json || op.right == Operand::JsonPath) {
                expected.opaqueName = {op.right == Operand::Json ? "jsonb" : "jsonpath"};
              } else {
                expected = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
                expected.arrayDimensions = op.right == Operand::Keys ? 1 : 0;
              }
              here(args.back(), expected);
            }
            if (op.right == Operand::Json && postgresNativeType(right, "jsonb"))
              here(args.front(), right);
          } else if ((e.kind == ExprKind::Binary || e.kind == ExprKind::LikeEscape) && args.size() >= 2 &&
                     (postgresRegexMatchOperator(e.value) || postgresSimilarMatchOperator(e.value))) {
            for (auto argument : args) here(argument, text);
          } else if (e.kind == ExprKind::Quantified && !args.empty() &&
                     postgresRegexMatchOperator(std::string_view(e.value).substr(0, e.value.find(' ')))) {
            here(args.front(), text);
            if (!e.query && args.size() == 2) {
              auto array = text;
              array.arrayDimensions = 1;
              here(args.back(), array);
            }
          } else if (e.kind==ExprKind::Subscript && !args.empty() && typeOf(args.front()).arrayDimensions) {
            for (auto i=std::next(args.begin());i!=args.end();++i) here(*i,integer);
          } else if (e.kind==ExprKind::In && !e.query && args.size()>1) {
            const auto &left=typeOf(args.front());
            // With an exact integer left side and only untyped parameters
            // and NULLs in the list, no right operand changes type selection.
            if (!left.arrayDimensions && left.opaqueName.empty() &&
                left.family==TypeFamily::Integer && left.unsignedInteger==false &&
                (left.bits==16 || left.bits==32 || left.bits==64) &&
                std::all_of(std::next(args.begin()),args.end(),[&](ExprId id) {
                  tick(0);
                  const auto &item=q.expressions.at(id);
                  return parameter(item) || item.kind==ExprKind::Null;
                }))
              for (auto i=std::next(args.begin());i!=args.end();++i) here(*i,left);
          } else if (e.kind==ExprKind::Quantified && !e.query && args.size()==2) {
            auto array=typeOf(args[1]);
            if (array.arrayDimensions) {
              array.arrayDimensions=0;
              here(args[0],array);
            } else {
              auto element=typeOf(args[0]);
              if (!element.arrayDimensions && knownPgCategory(element)) {
                element.arrayDimensions=1;
                here(args[1],element);
              }
            }
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     std::find(std::begin(comparisons), std::end(comparisons), e.value) != std::end(comparisons)) {
            here(args[0], typeOf(args[1]));
            here(args[1], typeOf(args[0]));
          } else if (e.kind == ExprKind::Binary && args.size() == 2 && (e.value == "AND" || e.value == "OR")) {
            here(args[0], boolean);
            here(args[1], boolean);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     (e.value == "+" || e.value == "-" || e.value == "*" || e.value == "/" || e.value == "%")) {
            // A known native exact operand supplies a same-type
            // operator candidate. This can conflict with a later assignment
            // coercion; do not label that parameter with the target type alone.
            const auto observeExactOperand = [&](ExprId expression, ExprId other) {
              const auto &type = typeOf(other);
              const bool integer=type.family==TypeFamily::Integer && type.unsignedInteger==false &&
                  (type.bits==16 || type.bits==32 || type.bits==64);
              const bool numeric=type.family==TypeFamily::Decimal && type.flavor.empty();
              if ((integer || numeric) && !type.arrayDimensions && type.opaqueName.empty())
                here(expression, type);
            };
            observeExactOperand(args[0], args[1]);
            observeExactOperand(args[1], args[0]);
          } else if (e.kind == ExprKind::Unary && args.size() == 1 && e.value == "NOT") {
            here(args.front(), boolean);
          } else if (e.kind == ExprKind::Case && !args.empty()) {
            const auto expected = c.model.types.get(e.sqlType);
            const bool simple = e.value == "simple";
            for (std::size_t i = simple ? 1 : 0; i + 1 < args.size() - 1; i += 2) {
              tick(0);
              if (!simple) here(args[i], boolean);
              here(args[i + 1], expected);
            }
            here(args.back(), expected);
          } else if (e.kind==ExprKind::Call && !args.empty()) {
            const auto op = builtinOperator(c.model.sourceProfile(), e.name, e.nameQuoted, args.size());
            if (op && op->nativeParameters &&
                (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog") &&
                (e.name.size() == 2 || postgresCatalogOperatorsFirst(q.context))) {
              const auto &parameters = *op->nativeParameters;
              for (std::size_t i = 0; i < std::min(args.size(), parameters.size()); ++i) {
                const auto &value = q.expressions.at(args[i]);
                here(value.kind == ExprKind::NamedArgument ? value.operands.front() : args[i], parameters[i]);
              }
            }
            if (c.options.extension == SqlExtension::None && op && op->name == "NULLIF" &&
                !e.routineResolved && args.size() == 2 && postgresCatalogOperatorsFirst(q.context)) {
              // An unknown argument takes its peer's type for equality.
              // Two unknowns resolve to text, even when both are parameters.
              const auto &left = typeOf(args[0]), &right = typeOf(args[1]);
              if (pgUntyped(left) && pgUntyped(right)) {
                here(args[0], text);
                here(args[1], text);
              } else {
                here(args[0], right);
                here(args[1], left);
              }
            }
            if (c.options.extension == SqlExtension::None && op &&
                (op->name == "RANDOM" || op->name == "RANDOM_NORMAL") &&
                (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
              const auto &expected = c.model.types.get(e.sqlType);
              for (auto argument : args) {
                const auto &value = q.expressions.at(argument);
                here(value.kind == ExprKind::NamedArgument ? value.operands.front() : argument, expected);
              }
            }
            if (op && op->kind==RoutineKind::Window &&
                (!e.routineResolved || (e.extraOrEmpty().routineSchema=="pg_catalog" && e.routineKind==RoutineKind::Window))) {
              if (op->name=="NTILE") here(args.front(),integer);
              else if (args.size()>=2 && (op->name=="NTH_VALUE" || op->name=="LAG" || op->name=="LEAD"))
                here(args[1],integer);
            }
            if (e.extraOrEmpty().withinGroup && op && op->requiresWithinGroup && args.size()==2 &&
                (!e.routineResolved || e.extraOrEmpty().routineSchema=="pg_catalog")) {
              SqlType fraction;
              fraction.family=TypeFamily::Floating;
              fraction.bits=64;
              here(args.front(),fraction);
            }
            const bool series=op && op->name=="GENERATE_SERIES" &&
                c.model.types.get(e.sqlType).family==TypeFamily::Integer &&
                (!e.routineResolved || e.extraOrEmpty().routineSchema=="pg_catalog");
            if (series || (op && !e.routineResolved &&
                (op->name=="COALESCE" || extremumName(op->name))))
              for (auto id : args) {
                tick(0);
                here(id, c.model.types.get(e.sqlType));
              }
          }
        }
        here(q.prewhere, boolean);
        here(q.where, boolean);
        here(q.qualify, boolean);
        here(q.having, boolean);
        if (q.hierarchy) {
          here(q.hierarchy->startWith, boolean);
          here(q.hierarchy->connectBy, boolean);
        }
        for (const auto &arm : q.conflicts) {
          here(arm.targetWhere, boolean);
          here(arm.where, boolean);
        }
        here(q.mergeOn, boolean);
        for (const auto &clause : q.mergeClauses) {
          here(clause.condition, boolean);
          here(clause.deleteWhere, boolean);
        }
        if ((localParameters || q.insertSource == InsertSource::Query) && q.catalogChecked &&
            q.targetTable && *q.targetTable < q.tables.size()) {
          const auto &target = q.tables[*q.targetTable];
          if (target.definition && target.definition->complete && target.definition->arityKnown) {
            const auto &columns = target.definition->columns;
            std::map<std::string_view, std::size_t> ordinals;
            std::vector<std::size_t> implicitOrdinals;
            const auto targetType = [&](std::size_t ordinal) {
              return ordinal < columns.size() ? binding({*q.targetTable, ordinal, q.id}, 0) : SqlType{};
            };
            const auto positionType = [&](const auto &names, std::size_t position) {
              if (names.empty()) return position < implicitOrdinals.size() ?
                  targetType(implicitOrdinals[position]) : SqlType{};
              if (position >= names.size()) return SqlType{};
              const auto found = ordinals.find(names[position]);
              return found != ordinals.end() ? targetType(found->second) : SqlType{};
            };
            for (std::size_t i = 0; i < columns.size(); ++i) {
              tick(0);
              ordinals.emplace(columns[i].name, i);
              if (!columns[i].hidden) implicitOrdinals.push_back(i);
            }
            const auto row = [&](const auto &names, const auto &values) {
              for (std::size_t i = 0; i < values.size(); ++i) {
                tick(0);
                here(values[i], positionType(names, i));
              }
            };
            const auto assigned = [&](const std::vector<Assignment> &assignments) {
              const auto observeAssignment = [&](ExprId lhs, ExprId rhs) {
                const auto &column = q.expressions.at(lhs);
                if (column.kind==ExprKind::Subscript && !column.operands.empty()) {
                  const auto &base=q.expressions.at(column.operands.front());
                  if (base.binding && base.binding->scope==q.id && base.binding->table==*q.targetTable)
                    here(rhs,typeOf(lhs));
                } else if (column.binding && column.binding->scope == q.id && column.binding->table == *q.targetTable)
                  here(rhs, targetType(column.binding->column));
              };
              for (const auto &assignment : assignments) {
                tick(0);
                if (!assignment.value || assignment.sqlServerOperation == SqlServerScalarOperator::XmlModify) continue;
                if (assignment.targets.empty()) {
                  if (assignment.sqlServerVariable && assignment.sqlServerOperation == SqlServerScalarOperator::Assign)
                    here(assignment.value, typeOf(assignment.sqlServerVariable));
                  continue;
                }
                if (assignment.targets.size() == 1) {
                  observeAssignment(assignment.targets.front(), assignment.value);
                  continue;
                }
                const auto &tuple = q.expressions.at(assignment.value);
                if (tuple.kind != ExprKind::Row || tuple.operands.size() != assignment.targets.size()) continue;
                for (std::size_t i = 0; i < tuple.operands.size(); ++i) {
                  tick(0);
                  observeAssignment(assignment.targets[i], tuple.operands[i]);
                }
              }
            };
            assigned(q.assignments);
            for (const auto &arm : q.conflicts) assigned(arm.assignments);
            if (q.insertSource == InsertSource::Values)
              for (const auto &values : q.rows) row(q.columns, values);
            if (q.insertSource == InsertSource::Query && q.source > first && q.source <= end) {
              const auto &input = c.model.queries[q.source - 1];
              if (!input.setOperation && !input.valuesQuery)
                for (std::size_t i = 0; i < input.projections.size(); ++i) {
                  tick(0);
                  observe(input, input.projections[i].expression, positionType(q.columns, i));
                }
            }
            for (const auto &clause : q.mergeClauses) {
              assigned(clause.assignments);
              if (clause.action == MergeAction::Insert) row(clause.columns, clause.values);
            }
          }
        }
        here(q.limit, q.limitUnit == RowLimitUnit::Percent ? percentage : bigint);
        here(q.offset, bigint);
        if (q.valuesQuery) {
          for (const auto &row : q.rows)
            for (std::size_t column = 0; column < std::min(row.size(), q.projections.size()); ++column) {
              tick(0);
              here(row[column], typeOf(q.projections[column].expression));
            }
        }
        if (q.setOperation && !q.setOperation->recursive) {
          for (const auto arm : {q.setOperation->left, q.setOperation->right}) {
            if (arm <= first || arm > end) continue;
            const auto &input = c.model.queries[arm - 1];
            if (input.projections.size() != q.projections.size()) continue;
            for (std::size_t column = 0; column < input.projections.size(); ++column) {
              tick(0);
              observe(input, input.projections[column].expression,
                      typeOf(q.projections[column].expression));
            }
          }
        }
      }
      if (candidates.empty()) continue;
      for (auto index = std::size_t(first); index < end; ++index)
        for (auto &e : c.model.queries[index].expressions) {
          tick(0);
          if (!parameter(e)) continue;
          const auto found = candidates.find(e.value);
          if (found != candidates.end() && !found->second.conflicting) {
            e.sqlType = intern(found->second.type);
            changed |= e.sqlType != 0;
          }
        }
    }
    return changed;
  }
  void validateSnowflakeFlatten(const ModelStatement &query);
  void validateSqlServerXmlContextNodes(const ModelSelect &query);
  explicit TypeInferenceEngine(Compilation &context):c(context),states(c.model.queries.size()),nullableTables(c.model.queries.size()){}
  void validateCubridCollectionWrites(const ModelStatement &q);
  bool inferExpressionTail(QueryId query, ExprId id, ModelStatement &q, ModelExpression &e, std::vector<SqlType> &operands, SqlType &type, std::size_t depth);
  void run(const std::vector<QueryId> &bindingOrder, std::size_t startQuery = 0, std::size_t startBinding = 0);
};
} // namespace type_inference_detail
} // namespace quesail::sql::compiler
