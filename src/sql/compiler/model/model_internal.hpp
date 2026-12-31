#pragma once

#include "quesail/sql/compiler/extremum.hpp"
#include "doris_policy.hpp"
#include "doris_collections.hpp"
#include "db2i.hpp"
#include "polardb_postgres.hpp"
#include "vitess_vschema.hpp"
#include "vitess_inspection.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "aggregate_functions.hpp"
#include "index_hints.hpp"
#include "query_output_usage.hpp"
#include "query_name_rules.hpp"
#include "local_scope.hpp"
#include "trino_prepared.hpp"
#include "trino_types.hpp"
#include "mariadb_sequences.hpp"
#include "postgres_view.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "stack_budget.hpp"
#include "oracle_sequence.hpp"
#include "mysql_array_index.hpp"
#include "mysql_generated.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_ndb.hpp"
#include "mysql_signal.hpp"
#include "mysql_privileges.hpp"
#include "oracle_grouping.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "oracle_index.hpp"
#include "oracle_partition.hpp"
#include "oracle_privileges.hpp"
#include "oracle_view.hpp"
#include "postgres_explain.hpp"
#include "postgres_extension.hpp"
#include "postgres_maintenance.hpp"
#include "postgres_privileges.hpp"
#include "postgres_publication.hpp"
#include "postgres_subscription.hpp"
#include "postgres_role.hpp"
#include "postgres_temporal_constraints.hpp"
#include "postgres_partition.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_dynamic.hpp"
#include "sqlserver_type_methods.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_syntax.hpp"
#include "sqlserver_table_switch.hpp"
#include "sqlserver_partition_ddl.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include "parser.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>

namespace quesail::sql::compiler::model_detail {

std::string identifier(const Compilation &c, const NamePart &name);
std::vector<std::string> qualified(const Compilation &c, const std::vector<NamePart> &parts);
std::optional<bool> mySqlTransitionRow(const NameResolutionContext &context, const ModelExpression &e);
ValueType literalType(const ModelExpression &e);
std::optional<SourceRange> trinoColumnOrQuery(const ParsedProgram &parsed, ExprId root);
void inspectPreparedSource(const Compilation &owner, const ModelExpression &source, ModelPrepared &p);

struct CteBinding {
  QueryId query = 0;
  std::shared_ptr<const TableDefinition> table;
  QueryId recursiveOwner = 0, recursiveMember = 0;
  CteMaterialization materialization = CteMaterialization::Default;
  bool hasRows = true;
  bool derbyTransition = false;
};
struct Ctes {
  const Ctes *parent = nullptr;
  std::unordered_map<std::string, CteBinding> local;
  std::size_t mySqlWithClauses = 0;

  struct Scalar {
    ClickHouseScalarReference reference;
    std::size_t visibleFrom;
  };
  std::unique_ptr<std::unordered_map<std::string, Scalar>> scalars{};
  const Ctes *visibleScope() const { return local.empty() && !scalars ? parent : this; }
  ClickHouseScalarReference findScalar(const std::string &name, std::size_t at) const {
    for (auto *scope = visibleScope(); scope; scope = scope->parent) {
      if (!scope->scalars) continue;
      auto found = scope->scalars->find(name);
      if (found != scope->scalars->end() && found->second.visibleFrom <= at)
        return found->second.reference;
    }
    return {};
  }
  const CteBinding *find(const std::string &key) const {
    for (auto *scope = visibleScope(); scope; scope = scope->parent) {
      const auto found = scope->local.find(key);
      if (found != scope->local.end()) return &found->second;
    }
    return nullptr;
  }
};
struct ShapeColumn {
  std::string name;
  ValueType type;
  std::vector<ColumnBinding> bindings;
  bool hidden = false;
};
struct Shape {
  std::vector<ShapeColumn> columns;
  bool complete = true, arityKnown = true;
  bool hasRightOuter = false;
};
using Visible = std::vector<std::size_t>;
struct Frame {
  const ModelSelect *query;
  Visible visible;
  std::shared_ptr<const Shape> shape;
};
using Frames = std::vector<Frame>;
struct PendingExpressions {
  std::unordered_map<ExprId, QueryId> queries;
  // A dotted T-SQL invocation can name a column method or a scalar function.
  // Keep the receiver's token span until the visible FROM inputs are bound.
  // Keep token spans in the AST only until table/alias lookup determines
  // whether a dotted name has a STRUCT suffix.
  std::unordered_map<ExprId, QualifiedName> dorisPaths;
  std::unordered_map<ExprId, SourceRange> sqlServerReceivers;
};
struct RestoreNamespace {
  NameResolutionContext &names;
  std::optional<std::string> database, schema;
  ~RestoreNamespace() {
    if (database) names.database = std::move(*database);
    if (schema) names.schema = std::move(*schema);
  }
};

class Lowering {

public:
  Lowering(Compilation &c, const ParsedProgram &parsed, const CatalogSnapshot *catalog,
           const NameResolutionContext &names, std::vector<QueryId> &bindingOrder)
      : c(c), parsed(parsed), catalog(catalog), names(names),
        foldCteCase(detail::foldQueryNames(c.dialect, c.options.extension) ||
                    (c.dialect != Dialect::CouchbaseSql && catalog && catalog->relationNameEquals("A", "a"))),
        bindingOrder(bindingOrder) {}

  void finishOutputUsage() {
    outputUsage.finish();
  }
  QueryId run(const ModelStatement &s, const Ctes &parentCtes = {}, Frames outer = {},
              const ModelStatement::CTE *recursiveCte = nullptr, bool commandBody = false,
              bool oracleSequenceProjection = false, Ctes *mySqlQueryCtes = nullptr);
  std::shared_ptr<const TableDefinition> queryOutput(QueryId id);
  void refreshDerivedTableDefinition(QueryId root);
  std::shared_ptr<const SqlServerBatchAnalysis> sqlServerBatchResults();

  std::shared_ptr<const std::vector<MySqlExpressionWrite>> takeMySqlExpressionWrites() {
    if (mysqlExpressionWrites.empty()) return {};
    mysqlWrittenNames.clear();
    return std::make_shared<const std::vector<MySqlExpressionWrite>>(std::exchange(mysqlExpressionWrites, {}));
  }
  void resolveTrinoProjection(ModelSelect &query, ModelProjection &projection, const Visible &visible);
  void bindCompositeProjection(ModelSelect &query, ModelProjection &projection);


  std::optional<std::size_t> selectArity(QueryId id) {
    const auto &statement = c.model.queries.at(id - 1);
    if (statement.kind != StatementKind::Select || statement.sqlServerAssignsFromSelect())
      return {};
    if (statement.setOperation && !statement.tables.empty() &&
        statement.tables.front().definition && !statement.tables.front().definition->arityKnown)
      return {};
    const auto definition = output(statement);
    if (definition.arityKnown)
      return definition.columns.size();
    return {};
  }


private:
  void validateSqlServerXmlModify(const SqlType *type, ValueType category, SourceRange origin) {
    if (!names.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
      c.report(DiagnosticCode::InvalidQueryShape, origin, "XML modify requires SET QUOTED_IDENTIFIER ON");
    if ((type && (type->family != TypeFamily::Unknown || !type->opaqueName.empty()) &&
         sqlServerMethodOwner(type->opaqueName) != SqlServerMethodOwner::Xml) ||
        (!type && category != ValueType::Unknown && category != ValueType::Null))
      c.report(DiagnosticCode::InvalidQueryShape, origin, "XML modify requires an XML variable or column");
  }
  std::shared_ptr<const ModelSqlServerScalarAssignment> lowerSqlServerAssignment(const ModelSqlServerScalarAssignment &syntax);

  std::string scalarNameKey(std::string_view name) const {
    return names.sqlServerScalarCaseSensitive == false ? asciiUpper(name) : std::string(name);
  }
  std::optional<std::size_t> resolveSqlServerScalar(std::string_view name, SourceRange origin,
                                                    bool requireKnown = false);
  void validateSqlServerSequenceDefaults(const ModelStatement &query);


  void validateOracleSequenceUse(const ModelStatement &query, bool allowProjection) {
    if (std::none_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
          return expression.kind == ExprKind::OracleSequenceValue;
        })) return;
    const auto allowed = detail::oracleSequenceSlots(query, allowProjection, c.options, [&] { checkStop(c); });
    for (std::size_t id = 1; id < query.expressions.size(); ++id) {
      const auto &expression = query.expressions[id];
      if (expression.kind == ExprKind::OracleSequenceValue && !allowed[id])
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Oracle sequence " + expression.value + " is not permitted in this clause or query block");
    }
  }
  void lowerPackage(ModelStatement &statement,const ModelPackage &syntax,
                    const std::unordered_map<ExprId,ExprId> &ids);

  std::string cteKey(const std::string &name) const { return foldCteCase ? asciiUpper(name) : name; }
  std::vector<std::size_t> cteDependencyOrder(const ModelStatement &owner);
  void bindCteTraversal(const ModelSelect::CTE &syntax, const ModelSelect &owner, ModelSelect::CTE &cte,
                        TableDefinition &definition, const std::unordered_map<ExprId, ExprId> &ids);
  std::vector<ExprId> expressionInputs(const ModelStatement &s);
  void lowerPostgresTrigger(const ModelTrigger &syntax, ModelTrigger &trigger, SourceRange origin);

  bool lowerLateralAsApply(const ModelStatement &s, const ModelRelation &r) const {
    if (!r.lateral || r.implicitLateral || c.dialect == Dialect::Trino ||
        c.dialect == Dialect::GoogleSql || c.dialect == Dialect::SparkSql || c.dialect == Dialect::Snowflake)
      return false;
    const auto &right = s.relations.at(r.right - 1);
    return right.left || (!s.tables.at(right.table).postgresTableFunction && !s.tables.at(right.table).postgresJsonTable);
  }
  Visible lateralInputs(const ModelStatement &s, RelationId root, std::size_t built);

  Visible lateralTableInputs(const ModelStatement &s, const ModelTable &table, std::size_t built) {
    auto inputs = table.lateralOuter ? lateralInputs(s, table.lateralOuter, built) : Visible{};
    if (table.lateralLeft) {
      auto joined = lateralInputs(s, table.lateralLeft, built);
      inputs.insert(inputs.end(), joined.begin(), joined.end());
    }
    return inputs;
  }
  void validateRowSourceArgument(const ModelStatement &query, ExprId root,
                                 const std::unordered_set<std::size_t> &forbiddenTables,
                                 std::string_view operation = "UNNEST");
  SqlType earlyRowSourceType(const ModelStatement &query, ExprId id, std::size_t depth = 0);
  std::shared_ptr<const ModelGoogleSqlValueTable> googleSqlValueFields(
      const ModelStatement &query, GoogleSqlValueTableSyntax syntax, const Visible &visible, const Shape &shape);
  SqlType googleSqlEarlyValueType(const ModelStatement &query, std::size_t depth = 0);
  void bindSparkGenerator(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                            ModelTable &output, const std::unordered_map<ExprId, ExprId> &ids, std::size_t tableOffset,
                            const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries);
  void bindRedshiftSuperSource(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                               ModelTable &output, ExprId input, std::size_t tableOffset,
                               const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries);
  void bindGoogleSqlUnnest(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                           ModelTable &output, ExprId argument, std::size_t tableOffset,
                           const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries);
  TableDefinition derbyTableFunctionOutput(ModelExpression &call);
  std::optional<TableDefinition> firebirdProcedureOutput(const std::vector<std::string> &name,
                                                         std::size_t arguments, SourceRange origin, bool explicitCall);
  TableDefinition postgresFunctionOutput(const ModelSelect &query, const ModelTable &table,
                                         ModelPostgresTableFunction &function);
  TableDefinition sqlServerFunctionOutput(const ModelSelect &m, const ModelTable &table,
                                          const ModelSqlServerTableFunction &function, SourceRange origin);
  void validateDistribution(const ModelDdl &ddl, StatementKind statement);
  void applyRowMatch(const ModelRowMatch &syntax,ModelTable &table);
  void applyPivot(const ModelPivot &syntax, const std::unordered_map<ExprId, ExprId> &ids,
                  const ModelSelect &query, ModelTable &table);
  void applyUnpivot(const ModelUnpivot &syntax,const std::unordered_map<ExprId,ExprId> &ids,
                    const ModelSelect &query,ModelTable &table);
  std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>>
  postgresJsonTableColumns(const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &syntax,
                           const std::unordered_map<ExprId, ExprId> &ids, TableDefinition &output,
                           std::set<std::string> &seen, bool nested);
  std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>>
  jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> &syntax,
                   TableDefinition &output, std::set<std::string> &seen, bool complemented);
  void finishValuesOutput(ModelSelect &q);
  QueryId lowerPostgresRecursiveView(const ModelStatement &syntax, const Ctes &parent, const Frames &outer);


  void assignCteColumns(TableDefinition &definition, const std::vector<std::string> &names,
                        SourceRange origin) {
    if (c.dialect == Dialect::PostgreSQL) {
      if (!definition.arityKnown || names.size() <= definition.columns.size())
        applyDerivedColumnAliases(definition, names, origin);
      return;
    }
    definition.columns.resize(names.size());
    for (std::size_t i = 0; i < names.size(); ++i)
      definition.columns[i].name = names[i];
    definition.complete = true;
    definition.arityKnown = true;
  }
  void deduplicateDuckDbColumns(TableDefinition &definition);
  void renamePostgresRelationColumns(const ModelTable &source, ModelTable &table);
  void applyDerivedColumnAliases(TableDefinition &definition, const std::vector<std::string> &aliases,
                                 SourceRange origin);
  void applySqliteBooleanOutputNames(TableDefinition &definition) const;
  bool validateRecursiveMember(const ModelStatement &syntax, const ModelSelect &member,
                               QueryId owner);

  DialectProfile activeProfile() const { return {c.dialect, c.options.extension}; }
  Compilation &c;
  const ParsedProgram &parsed;

  detail::QueryOutputUsage outputUsage{c}
;
  std::unordered_map<QueryId, std::vector<std::string>> postgresTargetLabels;
  std::size_t loweringDepth = 0, cteDependencyVisits = 0;
  const CatalogSnapshot *catalog;
  NameResolutionContext names;
  std::optional<LocalBindingIndex> localBindings;
  std::vector<std::string> fabricCteDefinitions;
  const bool foldCteCase;
  std::vector<QueryId> &bindingOrder;
  // A LIMIT can include nested scalar queries with their own pagination.
  std::unordered_set<QueryId> postgresPaginationScopes;
  std::unordered_set<std::string> scalarDeclarationNames;
  std::unordered_set<std::string> mysqlWrittenNames;
  std::vector<MySqlExpressionWrite> mysqlExpressionWrites;
  std::size_t inferredColumns = 0, duckDbGeneratedNameBytes = 0, inheritedCommentBytes = 0;
  std::size_t duckDbColumnEvaluationBudget = 100000;
  std::unordered_map<QueryId, std::shared_ptr<const Shape>> queryShapes;
  std::unordered_map<QueryId, std::map<std::string_view, std::size_t, std::less<>>> couchbaseLocalNames;

  const ExternalSymbol *localBinding(const std::vector<std::string> &name, bool record = false) {
    if (names.localScope) return names.localScope->find(name, record);
    if (names.locals.empty()) return nullptr;
    if (!localBindings) {
      auto &index = localBindings.emplace();
      for (std::size_t i = 0; i < names.locals.size(); ++i) {
        if ((i & 255u) == 0) checkStop(c);
        index.add(names.locals[i], i, activeProfile());
      }
    }
    return localBindings->find(names.locals, name, record);
  }
  bool bindOracleCollectionSubscript(const ModelSelect &query, ModelExpression &call, bool procedural);
  void bindOracleCollectionAccess(ModelSelect &query, ModelExpression &value);
  void bindOracleExceptionStatus(const ModelSelect &query, ModelExpression &expression);

  const ExternalSymbol *oracleCollectionReceiver(const std::vector<std::string> &name,
                                                  std::vector<std::string> &receiver) {
    if (!dialectSemanticTraits(activeProfile()).supportsOracleCompatCollections ||
        name.size() < 2 || name.size() > 3 ||
        (!names.localScope && names.locals.empty())) return nullptr;
    receiver.assign(name.begin(), std::prev(name.end()));
    const auto *local = localBinding(receiver);
    return local && local->symbol && local->oracleCollection ? local : nullptr;
  }
  bool validOracleCollectionMethod(const ModelSelect &query, const ExternalSymbol &receiver,
                                   const OracleCollectionMethodSpec &method, const std::vector<ExprId> &arguments,
                                   bool procedure, SourceRange origin);

  bool bindOracleCollectionProcedure(ModelStatement &query) {
    std::vector<std::string> receiver;
    const auto *local = oracleCollectionReceiver(query.routine, receiver);
    if (!local) return false;
    const auto *method = oracleCollectionMethodSpec(dialectSemanticTraits(activeProfile()).supportsOpenGaussOracleCompat ? asciiUpper(query.routine.back()) : query.routine.back());
    if (!method)
      c.report(DiagnosticCode::UnknownRoutine, query.origin, "unknown Oracle collection method: " + query.routine.back());
    else if (validOracleCollectionMethod(query, *local, *method, query.arguments, true, query.origin))
      query.mutExt().oracleCollectionProcedure = OracleCollectionProcedure{method->method, local->symbol};
    return true;
  }
  bool bindOracleCollectionMethod(const ModelSelect &query, ModelExpression &access,
                                  const Visible &visible, const Frames &outer);
  QueryId lowerDuckDbMacroBody(const BasicDuckDbMacro<std::string, std::vector<std::string>> &macro,
                              const ModelStatement &body, const Ctes &ctes, const Frames &outer);
  void lowerPostgresSchemaElements(const ModelPgNamespace &syntax, ModelDdl &ddl);

  [[noreturn]] void limit(const char *message) {
    c.report(DiagnosticCode::ResourceLimit, {}, message);
    throw CompilationAborted{};
  }

  void addInspectionOutput(ModelStatement &statement, TableDefinition definition) {
    chargeColumns(definition.columns.size());
    ModelTable output;
    output.name = {definition.name};
    output.pseudo = true;
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    statement.scope.tables.push_back({output.name.front(), 0});
    statement.tables.push_back(std::move(output));
    ModelRelation leaf;
    statement.relations.push_back(leaf);
    statement.from = RelationId(statement.relations.size());
  }


  void chargeColumns(std::size_t count) {
    checkStop(c);
    if (count > c.options.limits.columnsPerQuery ||
        count > c.options.limits.inferredColumns - inferredColumns)
      limit("inferred column budget exceeded");
    inferredColumns += count;
  }
  std::shared_ptr<const Shape> shapeForTables(const ModelSelect &m,
                                              const Visible &visible);
  void bindPostgresReturning(const PostgresReturning<NamePart> &syntax,
                             ModelStatement &m, Visible &visible);
  ModelTable insertedRow(const ModelStatement &m, const ModelConflict &arm);
  std::vector<std::shared_ptr<const Shape>>
  relationShapes(const ModelSelect &m);
  void sqliteJoinColumns(const ModelSelect &m, const ModelRelation &relation,
                         const Shape &left, const Shape &right, Shape &out);

  bool mysqlColumnNames() const {
    return isMySqlDialect(c.dialect);
  }
  void validateFirebirdUpsert(const ModelStatement &model, const ModelStatement &statement,
                             const TableDefinition *definition);

  bool columnEquals(std::string_view a, std::string_view b) const {
    return a == b || (catalog && catalog->columnNameEquals(a, b)) ||
           ((mysqlColumnNames() || detail::foldQueryNames(c.dialect, c.options.extension)) &&
            asciiUpper(a) == asciiUpper(b));
  }

  bool declaredColumnEquals(const ColumnDefinition &column, std::string_view name) const {
    return columnEquals(column.name, name) ||
           (column.db2iSystemColumn && columnEquals(column.db2iSystemColumn->name, name));
  }
  void validateTargetColumns(const std::vector<std::string> &columns,
                             const std::vector<NamePart> &written,
                             const TableDefinition *def,
                             std::string_view operation);
  void validateDamengIdentityWrites(const ModelSelect &m, const ModelStatement &syntax);
  void validateH2GeneratedValueRows(const ModelSelect &m, const TableDefinition &table);
  void validateHsqlDbInsertPeriodValues(const ModelStatement &statement, const TableDefinition &table);
  void validateVerticaProjection(ModelStatement &statement, const ModelSelect &source);
  void validateImplicitInsertWidth(const ModelSelect &m, std::size_t supplied,
                                   SourceRange origin);

  bool relationEquals(std::string_view a, std::string_view b) const {
    if (detail::foldQueryNames(c.dialect, c.options.extension))
      return asciiUpper(a) == asciiUpper(b);
    return catalog ? catalog->relationNameEquals(a, b) : a == b;
  }

  std::shared_ptr<const BasicInformixRelationLocation<std::string>> lowerInformixLocation(
      const std::shared_ptr<const BasicInformixRelationLocation<NamePart>> &syntax) const {
    if (!syntax) return {};
    auto location = std::make_shared<BasicInformixRelationLocation<std::string>>();
    location->origin = syntax->origin;
    if (syntax->database) location->database = identifier(c, *syntax->database);
    if (syntax->server) location->server = identifier(c, *syntax->server);
    return location;
  }

  std::string_view informixDatabase(const ModelSelect &query, const ModelTable &table) const {
    const auto *location = table.informixLocation.get();
    if (location && location->database) return *location->database;
    if (table.definition && !table.definition->database.empty()) return table.definition->database;
    return query.context.database;
  }

  bool distinctInformixRelations(const ModelSelect &query, const ModelTable &left, const ModelTable &right) const {
    if (!left.alias.empty() || !right.alias.empty() || left.query || right.query || left.pseudo || right.pseudo)
      return false;
    const auto server = [](const ModelTable &table) -> std::string_view {
      const auto *location = table.informixLocation.get();
      return location && location->server ? std::string_view(*location->server) : std::string_view{};
    };
    if (server(left) != server(right)) return true;
    const auto first = informixDatabase(query, left), second = informixDatabase(query, right);
    if (!relationEquals(first, second) && (!first.empty() || !second.empty())) return true;
    return left.name.size() > 1 && right.name.size() > 1 && !relationEquals(left.name.front(), right.name.front());
  }
  bool matchesTable(const ModelSelect &m, std::size_t i, const std::vector<std::string> &prefix,
                    const BasicInformixRelationLocation<std::string> *location = nullptr) const;
  void expandOracleGroupingWildcards(ModelSelect &m, const Visible &visible, const Shape &shape);
  void validateJsonOutputNames(const ModelSelect &m);
  void validateDerbyUpdatableCursor(const ModelSelect &query);
  void validateRowLockTargets(ModelSelect &m, const Visible &visible, const std::shared_ptr<const Shape> &shape);
  using WildcardSlot = std::pair<std::size_t, std::size_t>;
  struct DorisWildcardColumns {
    std::set<WildcardSlot> excluded;
    std::map<WildcardSlot, const WildcardReplacement<std::string> *> replacements;
    bool complete = true;
  };
  DorisWildcardColumns dorisWildcardColumns(const ModelSelect &m, const ModelProjection &projection,
                                           std::shared_ptr<const Shape> joined, bool diagnose);
  struct DuckDbFieldName {
    std::string source;
    bool replaced;
  };
  bool appendDuckDbWildcard(const ModelSelect &query, const ModelProjection &projection,
                            const Shape &joined, const std::vector<std::string> &prefix,
                            TableDefinition &result, bool diagnose, bool returning = false,
                            std::vector<DuckDbFieldName> *fieldNames = nullptr);
  bool sameDuckDbSelector(const ModelSelect &query, ExprId left, ExprId right);
  // RE2 is the native engine. Evaluate only flat literal alternatives locally.
  // Unknown constructs retain their source pattern and an unresolved shape.
  struct DuckDbLiteralRegex {
    bool prefix = false, suffix = false, insensitive = false;
    std::vector<std::string> alternatives;
    bool matches(std::string_view field) const {
      const auto folded = insensitive ? asciiUpper(field) : std::string{};
      if (insensitive) field = folded;
      return std::any_of(alternatives.begin(), alternatives.end(), [&](const auto &literal) {
        if (prefix && suffix) return field == literal;
        if (prefix) return field.substr(0, literal.size()) == literal;
        if (suffix) return field.size() >= literal.size() && field.substr(field.size() - literal.size()) == literal;
        return field.find(literal) != std::string_view::npos;
      });
    }
  };
  std::optional<DuckDbLiteralRegex> duckDbLiteralRegex(std::string_view pattern);
  std::optional<std::string> duckDbComputedPattern(const ModelSelect &query, ExprId id, std::size_t depth = 0);
  TableDefinition expandDuckDbColumns(const ModelSelect &query, ExprId id, bool returning,
                                      std::vector<DuckDbFieldName> &names);
  void prepareDuckDbColumns(ModelSelect &query);
  enum class OutputUse { Shape, Relation, CheckExclusions, PostgresView };
  TableDefinition output(const ModelSelect &m, OutputUse use = OutputUse::Shape, bool quiet = false);
  struct Lookup {
    std::vector<ColumnBinding> bindings;
    bool qualifier = false, complete = true, ambiguousQualifier = false;
    SourceRange qualifierDeclaration = {};
  };
  Lookup lookup(const Frame &frame, const ModelExpression &e) const;
  void bindCouchbaseInsertSource(ModelSelect &m, const Ctes &ctes, const Frames &outer,
                                 PendingExpressions &pending);


  static std::string_view couchbaseSourceAlias(const ModelTable &table) {
    return table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
  }

  bool couchbaseOuterName(const Frames &outer, std::string_view name) const {
    return std::any_of(outer.rbegin(), outer.rend(), [&](const auto &frame) {
      const auto locals = couchbaseLocalNames.find(frame.query->id);
      if (locals != couchbaseLocalNames.end() && locals->second.count(name)) return true;
      return std::any_of(frame.visible.begin(), frame.visible.end(), [&](const auto index) {
        return couchbaseSourceAlias(frame.query->tables[index]) == name;
      });
    });
  }
  void bindCouchbaseUpdates(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                            const Frames &outer, PendingExpressions &pending,
                            const std::shared_ptr<const Shape> &shape);
  void bindCouchbaseDeclarations(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                                 const Frames &outer, PendingExpressions &pending,
                                 const std::shared_ptr<const Shape> &shape);
  void bindCouchbaseName(ModelSelect &m, ModelExpression &e, const Visible &visible, const Frames &outer);


  void bindRedshiftSuperAttributes(ModelExpression &expression, std::size_t receiverParts) {
    expression.dialectMut().redshiftSuperColumnParts = static_cast<std::uint8_t>(receiverParts);
    if (!expression.dialectOrEmpty().redshiftSourcePath) return;
    for (auto i = receiverParts; i < expression.name.size(); ++i)
      if (!expression.nameQuoted[i]) expression.name[i] = expression.dialectOrEmpty().redshiftSourcePath->at(i);
  }
  bool bindRedshiftSuperPath(const Frame &frame, ModelExpression &expression);
  struct DorisPath {
    const QualifiedName *syntax = nullptr;
    std::size_t receiverParts = 0;
  };


  // Keep the projection's ID stable, but bind only the receiving column.
  // A field access is not a direct reference to that column, in particular
  // for grouping, lineage, editable results and optimizer substitutions.
  void lowerDorisPath(ModelSelect &query, ExprId id, const DorisPath &path);


  // Only fall back to a structured column after ordinary qualification
  // failed. Prefer the longest unambiguous receiver in the current scope.
  bool bindStructuredColumnPath(const Frame &frame, ModelExpression &expression,
                                DorisPath *doris = nullptr);
  void bindName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                const Frames &outer, std::shared_ptr<const Shape> shape, bool returningColumn = false,
                DorisPath *doris = nullptr);

  std::vector<std::string_view> namedActuals(const ModelSelect &query,
                                             const std::vector<ExprId> &arguments) const {
    if (c.dialect != Dialect::PostgreSQL && c.dialect != Dialect::Oracle && !query.ext().sqlServerExecute) return {};
    std::vector<std::string_view> names;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
      const auto &actual = query.expressions.at(arguments[i]);
      if (actual.kind != ExprKind::NamedArgument) continue;
      if (names.empty()) names.resize(arguments.size());
      names[i] = actual.name.front();
    }
    return names;
  }
  bool namedActualsMatch(const RoutineDefinition &routine,
                         const std::vector<std::string_view> &named) const;
  void bindOracleRecordConstructor(ModelSelect &query, ModelExpression &call, const RoutineDefinition &routine);
  void validateSqlServerTableArguments(const ModelStatement &query, const std::vector<ExprId> &arguments,
                                       std::size_t count, const RoutineDefinition &routine);
  ValueType validateRoutine(const std::vector<std::string> &name,
                            std::size_t arguments, bool procedure,
                            SourceRange origin, ModelExpression *call = nullptr,
                            const std::vector<std::string_view> &named = {},
                            bool executedModule = false, ModelSelect *owner = nullptr,
                            bool rowSource = false,
                            std::shared_ptr<const std::vector<RoutineFormalParameter>> *macroFormals = nullptr);
  bool bindAlias(ModelSelect &m, ModelExpression &expression,
                 const Visible &visible, std::shared_ptr<const Shape> shape,
                 bool inputFirst, bool groupInputOnly = false);
  std::shared_ptr<const TableDefinition> bindOracleMacroRelation(const ModelExpression &operand, const Ctes &ctes);
  void bindOracleMacroOperands(ModelSelect &query, const ModelExpression &call,
                               const std::vector<RoutineFormalParameter> &formals, const Ctes &ctes);
  bool bindSqliteBooleanName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                             const Frames &outer, const std::shared_ptr<const Shape> &shape);
  void setPostgresComposite(ModelExpression &expression, std::shared_ptr<const TableDefinition> shape,
                            SqlType type);


  void bindPostgresCompositeType(ModelExpression &expression, const SqlType *type,
                                 bool constructArray = false) {
    if (!type || type->opaqueName.empty()) return;
    const auto object = catalog->findPostgresType(names, type->opaqueName);
    if (!object || !object->postgresType || !object->postgresType->composite) return;
    auto bound = *type;
    if (constructArray) bound.arrayDimensions = 1; // PostgreSQL does not enforce a type's rank.
    setPostgresComposite(expression, object->postgresType->composite, std::move(bound));
  }
  void bindPostgresCompositeExpression(ModelSelect &query, ModelExpression &expression);
  void prepareSqlServerMethodType(const ModelSelect &query, ModelExpression &expression);
  struct SqlServerReceiverColumn {
    const ColumnDefinition *definition = nullptr;
    ColumnBinding binding;
    std::optional<SqlServerMethodOwner> owner;
    bool ambiguous = false;
  };
  SqlServerReceiverColumn sqlServerReceiverColumn(const Frame &frame, const ModelExpression &receiver,
                                                   const Frames &outer) const;
  void bindSqlServerXmlRowReceiver(ModelSelect &query, const ModelTable &table,
                                  ModelSqlServerTableFunction &function, const ModelTable &syntax,
                                  const std::shared_ptr<const Shape> &shape, const Frames &outer);
  bool bindSqlServerColumnMethod(ModelSelect &query, ExprId id, SourceRange origin, const Visible &visible,
                                 const Frames &outer, const std::shared_ptr<const Shape> &shape);
  void bindDb2OrderOf(const ModelSelect &query, ModelExpression &expression, const Visible &visible);
  void bindDb2iRecordNumber(ModelSelect &query, ModelExpression &expression,
                           const Visible &visible, const Frames &outer);
  void bind(ModelSelect &m, ExprId root, const Visible &visible,
            bool outputAlias, const Ctes &ctes, const Frames &outer,
            PendingExpressions &pending,
            std::shared_ptr<const Shape> shape, std::size_t expectedColumns = 1,
            bool inputFirst = false, bool nestedAliases = false,
            bool groupInputOnly = false, bool postgresGeneration = false,
            bool rowSourceCall = false, bool oracleOutputDestination = false);
  void foldRedshiftTable(ModelTable &table) const;
  void lowerTriggerBlock(const ModelStatement &s, ModelSelect &m,
                         std::shared_ptr<ModelTrigger> &trigger,
                         Ctes &derbyTriggerTables, std::string &triggerSchema,
                         RestoreNamespace &restoreNamespace);
  void lowerTablesBlock(const ModelStatement &s, ModelSelect &m,
                        const std::vector<ModelTable> &tables,
                        std::size_t tableOffset,
                        std::unordered_map<ExprId, ExprId> &ids,
                        const Ctes &ctes, const Frames &outer,
                        Ctes *mySqlQueryCtes, PendingExpressions &pendingQueries);
  void lowerDdlSyntaxBlock(const ModelStatement &s, ModelSelect &m,
                           const std::unordered_map<ExprId, ExprId> &ids,
                           const std::shared_ptr<ModelTrigger> &trigger,
                           const Ctes &ctes, PendingExpressions &pendingQueries);
  void validateDdlBlock(const ModelStatement &s, ModelSelect &m,
                        const Visible &visible,
                        const std::shared_ptr<const Shape> &visibleShape,
                        const Ctes &ctes, const Frames &outer,
                        PendingExpressions &pendingQueries);
  OrderItem lowerOrderItem(const std::unordered_map<ExprId, ExprId> &ids, OrderItem order) const;
  void bindClickHouseFill(ModelSelect &m, const Visible &scope, const Ctes &ctes, const Frames &frames,
                          PendingExpressions &pendingQueries, const std::shared_ptr<const Shape> &shape);
  bool lowerCtesAndSetOp(const ModelStatement &s, ModelSelect &m,
                         const std::unordered_map<ExprId, ExprId> &ids, Ctes &ctes, const Frames &outer,
                         Ctes *mySqlQueryCtes, const ModelStatement::CTE *recursiveCte, bool commandBody,
                         PendingExpressions &pendingQueries);
  void lowerRelationsBlock(const ModelStatement &s, ModelSelect &m, std::size_t tableOffset,
                           std::unordered_map<ExprId, ExprId> &ids);
  void lowerCommandsAndInspections(const ModelStatement &s, ModelSelect &m, std::size_t tableOffset,
                                   const std::unordered_map<ExprId, ExprId> &ids, const Ctes &ctes,
                                   const Frames &outer, PendingExpressions &pendingQueries);
  void lowerDmlClausesBlock(const ModelStatement &s, ModelSelect &m, std::unordered_map<ExprId, ExprId> &ids);
  std::optional<std::size_t> lowerQuerySourceAndInserts(const ModelStatement &s, ModelSelect &m,
                                                        const std::unordered_map<ExprId, ExprId> &ids,
                                                        const Ctes &ctes, const Frames &outer, bool commandBody,
                                                        PendingExpressions &pendingQueries);
  void bindSelectAndDmlBlock(const ModelStatement &s, ModelSelect &m, const Visible &visible,
                             const std::shared_ptr<const Shape> &visibleShape,
                             const std::vector<std::shared_ptr<const Shape>> &shapes,
                             const std::optional<std::size_t> &insertSourceWidth,
                             const std::unordered_map<ExprId, ExprId> &ids, const Ctes &ctes,
                             const Frames &outer, bool commandBody, bool oracleSequenceProjection,
                             PendingExpressions &pendingQueries);
};

void lowerDialectStatement(Compilation &c, const ModelStatement &s, ModelSelect &m);
bool lowerDialectStatementFromCst(Compilation &c, cst::StatementRef cstStmt, ModelSelect &m);

// Zero-copy CST lowering descriptors (no legacy AST reads).
struct CstExprLoweringInfo {
  cst::SyntaxKind kind = cst::SyntaxKind::EndOfFile;
  SourceRange range{};
  std::string_view text{};
  std::string_view opText{};
  cst::SyntaxRef primary{};
  cst::SyntaxRef secondary{};
  cst::SyntaxRef typeSpec{};
  cst::SyntaxRef overClause{};
  bool isStar = false;
  bool isSubquery = false;
  bool isWindowedCall = false;
  bool hasTypeSpec = false;
};

struct CstDmlLoweringInfo {
  std::optional<StatementKind> kind;
  SourceRange origin{};
  cst::SyntaxRef targetName{};
  cst::SyntaxRef whereClause{};
  cst::SyntaxRef returningClause{};
  std::vector<cst::ConflictClauseRef> conflicts;
  std::vector<cst::MergeActionClauseRef> mergeActions;
  std::vector<cst::AssignmentRef> assignments;
  std::size_t whenClauseCount = 0, elseClauseCount = 0;
  std::string_view transactionAction{};
  std::string_view savepointName{};
  bool hasColumnList = false;
  bool hasValues = false;
  bool hasSet = false;
  bool hasWhere = false;
  bool hasReturning = false;
};

struct CstSelectLoweringInfo {
  std::optional<StatementKind> kind;
  SourceRange origin{};
  std::optional<cst::WithClauseRef> withClause;
  std::optional<cst::SelectClauseRef> selectClause;
  std::optional<cst::FromClauseRef> fromClause;
  std::optional<cst::WhereClauseRef> whereClause;
  std::optional<cst::GroupByClauseRef> groupByClause;
  std::optional<cst::HavingClauseRef> havingClause;
  std::optional<cst::WindowClauseRef> windowClause;
  std::optional<cst::OrderByClauseRef> orderByClause;
  std::optional<cst::LimitClauseRef> limitClause;
  std::optional<cst::ReturningClauseRef> returningClause;
  std::optional<cst::SetOperationClauseRef> setOperationClause;
  std::size_t cteCount = 0, joinCount = 0, dialectClauseCount = 0, optionClauseCount = 0;
  std::size_t tableSourceCount = 0, onClauseCount = 0, usingClauseCount = 0;
  std::size_t whenClauseCount = 0, elseClauseCount = 0, windowFrameCount = 0, groupingSetsCount = 0;
  std::string_view setOpText{};
  bool hasStarProjection = false;
};

cst::StatementRef findCstStatementByRange(const Compilation &c, SourceRange range) noexcept;
cst::JoinClauseRef findCstJoinByRange(const Compilation &c, SourceRange range) noexcept;
std::optional<StatementKind> classifyCstStatementKind(cst::StatementRef stmt) noexcept;
std::optional<StatementKind> cstSourceStatementKind(cst::StatementRef stmt) noexcept;
std::optional<SourceRange> cstStarProjectionRange(cst::StatementRef stmt) noexcept;
bool cstSelectHasStarProjection(cst::StatementRef stmt) noexcept;
bool cstHasNonNullLimit(cst::StatementRef stmt) noexcept;
std::optional<bool> cstTrinoUnnestJoinIsOnTrue(cst::JoinClauseRef join,
                                               SourceRange *outRange = nullptr) noexcept;
std::string_view cstQualifiedNameLast(cst::SyntaxRef ref) noexcept;
std::size_t cstQualifiedNameParts(cst::SyntaxRef ref, std::string_view *out,
                                  std::size_t maxParts) noexcept;
CstExprLoweringInfo inspectCstExpr(cst::SyntaxRef expr) noexcept;
CstDmlLoweringInfo inspectCstDml(cst::StatementRef stmt);
CstSelectLoweringInfo inspectCstSelect(cst::StatementRef stmt);
bool lowerCstStatementHeader(Compilation &c, cst::StatementRef stmt, ModelSelect &m,
                             std::size_t loweringDepth = 1);

// CST-first semantic inspection helpers with legacy AST fallback while Tier A spans land.
std::optional<SourceRange> selectStarProjectionRange(
    const Compilation &c, const ParsedProgram &parsed, const ModelStatement &s, cst::StatementRef cstStmt = {});
std::optional<StatementKind> sourceStatementKind(
    const Compilation &c, const ParsedProgram &parsed, const ModelStatement &s, cst::StatementRef cstStmt = {});
bool trinoUnnestConditionIsTrue(
    const Compilation &c, const ParsedProgram &parsed, ExprId condition, SourceRange *outRange = nullptr,
    cst::JoinClauseRef cstJoin = {});
std::optional<SourceRange> directLimitCountRange(
    const Compilation &c, const ParsedProgram &parsed, QueryId queryId, cst::StatementRef cstStmt = {});

void lowerSelectStatementHeader(
    Compilation &c, const ParsedProgram &parsed, const ModelStatement &s, ModelSelect &m,
    const CatalogSnapshot *catalog, const NameResolutionContext &names,
    std::size_t loweringDepth,
    const std::function<const ExternalSymbol *(const std::vector<std::string> &)> &findLocal,
    cst::StatementRef cstStmt = {});
} // namespace quesail::sql::compiler::model_detail

namespace quesail::sql::compiler {
bool resolveDamengBuiltinRelation(const std::vector<std::string> &name,
                                  std::optional<TableDefinition> &out);
std::optional<TableDefinition> resolveQueryableSequenceRelation(const CatalogSnapshot *catalog, const NameResolutionContext &ctx, const std::vector<std::string> &name);
std::optional<TableDefinition> resolveQueryableSynonymRelation(const CatalogSnapshot *catalog, const NameResolutionContext &ctx, const std::vector<std::string> &name);
} // namespace quesail::sql::compiler
