#pragma once

#include <cstdint>
#include "doris_signature.hpp"
#include "olap_explain.hpp"
#include "sqlserver_query_hints.hpp"
#include "doris_columns.hpp"
#include "cockroach_hints.hpp"
#include "cockroach_index.hpp"
#include "cockroach_explain.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_alter_index.hpp"
#include "sqlserver_partition_ddl.hpp"
#include "sqlserver_local_scalar.hpp"
#include "conversion_internal.hpp"
#include "mysql_array_index.hpp"
#include "mysql_online_ddl.hpp"
#include "mysql_file_transfer.hpp"
#include "mysql_variables.hpp"
#include "db2_registers.hpp"
#include "db2_merge.hpp"
#include "oracle_collection.hpp"
#include "firebird_context.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "postgres_vector.hpp"
#include "parser.hpp"
#include "oracle_sequence.hpp"
#include "firebird_numeric.hpp"
#include "firebird_session.hpp"
#include "firebird_temporal.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/qualified_interval.hpp"
#include "sql_literal.hpp"
#include "sqlserver_syntax.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_session.hpp"
#include "postgres_explain.hpp"
#include "postgres_maintenance.hpp"
#include "postgres_privileges.hpp"
#include "postgres_role.hpp"
#include "postgres_namespace.hpp"
#include "oracle_privileges.hpp"
#include "mysql_privileges.hpp"
#include "mysql_replication.hpp"
#include "tidb_index.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>


namespace quesail::sql::compiler::printer_detail {

struct PrintFailure {
  DiagnosticCode code;
  std::string message;
};

class Printer {
  const ModelProgram &program;
  Dialect dialect;
  SqlExtension targetExtension;
  GenerationOptions options;
  ExpressionColumnResolver columns;
  ExpressionQueryResolver subqueries;
  std::string sql;
  std::size_t visits = 0, lastPoll = 0;
  std::vector<QueryId> active;
  std::size_t duckDbMacroParameterCount = 0;
  bool allowNamedWindowReferences = true;
  SourceRange origin;
  enum class ExpressionRoot { Default, Delimited, MySqlListBound, MySqlIndexKey };

  bool mysql() const {
    return isMySqlDialect(dialect);
  }

  bool pg() const { return dialect == Dialect::PostgreSQL; }

  bool h2() const { return dialect == Dialect::H2; }

  bool db2() const { return dialect == Dialect::Db2; }

  bool firebird() const { return dialect == Dialect::Firebird; }

  bool dameng() const { return targetExtension == SqlExtension::Dameng; }

  bool trino() const { return dialect == Dialect::Trino; }

  bool oracle() const { return dialect == Dialect::Oracle; }

  bool mssql() const { return dialect == Dialect::SQLServer; }

  bool sqlite() const { return dialect == Dialect::SQLite; }

  void mysqlSpecialIndexPrefix(const BasicMySqlSpecialIndex<std::string> &index) {
    if (program.sourceDialect != dialect ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlSpecialIndex))
      fail("FULLTEXT and SPATIAL index semantics require the native source engine");
    put(index.kind == MySqlIndexKind::FullText ? "FULLTEXT " : "SPATIAL ");
  }

  void mysqlIndexParser(const BasicMySqlSpecialIndex<std::string> &index) {
    if (!index.parser) return;
    if (index.kind != MySqlIndexKind::FullText) fail("WITH PARSER requires FULLTEXT");
    put(" WITH PARSER ");
    identifier(*index.parser);
  }

  void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) {
    if (program.sourceDialect != dialect ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlIndexVisibility))
      fail("index visibility requires an explicit target optimizer policy");
    if (dialect == Dialect::MariaDB)
      put(visibility.visible ? " NOT IGNORED" : " IGNORED");
    else
      put(visibility.visible ? " VISIBLE" : " INVISIBLE");
  }
  void arrayIndexExpression(const ModelStatement &q, const IndexElement &key);
  void indexExpression(const ModelStatement &q, const IndexElement &key, bool parenthesized = false);
  void tiDbIndexPredicate(const ModelStatement &q, ExprId predicate);

  bool nativeMySqlKey() const {
    return dialect == Dialect::MySQL && program.sourceDialect == dialect &&
           program.sourceExtension == SqlExtension::None && targetExtension == SqlExtension::None;
  }

  bool nativeKeyOptions() const {
    return nativeMySqlKey() || (dialect == Dialect::TiDB && program.sourceDialect == dialect);
  }
  void mysqlDdlDirectives(const ModelDdl &d);

  void mysqlIndexComment(const std::string &comment) {
    if (!nativeKeyOptions()) fail("索引注释需要原数据库方言");
    put(" COMMENT ");
    literal(comment);
  }
  void dorisIndexOptions(const DorisIndexOptions &index);
  void starRocksIndexOptions(const StarRocksIndexOptions &index);
  void tableIndex(const ModelStatement &q, const BasicTableIndex<std::string> &definition, bool guard = false);

  [[noreturn]] void
  fail(std::string message,
       DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) const {
    throw PrintFailure{code, std::move(message)};
  }

  void poll() {
    if (options.shouldStop && options.shouldStop())
      fail("SQL generation stopped", DiagnosticCode::Stopped);
  }

  void tick() {
    if (++visits > options.maxVisits)
      fail("SQL generation visit limit exceeded",
           DiagnosticCode::ResourceLimit);
    if ((visits & 255u) == 0)
      poll();
  }

  void put(std::string_view text) {
    if (text.size() > options.maxBytes - sql.size())
      fail("generated SQL byte limit exceeded", DiagnosticCode::ResourceLimit);
    sql.append(text.data(), text.size());
    if (sql.size() - lastPoll >= 4096) {
      lastPoll = sql.size();
      poll();
    }
  }
  std::string quotedIdentifier(const std::string &name) const;

  void identifier(const std::string &name) { put(quotedIdentifier(name)); }
  void parameter(std::string_view value, bool userVariable = false);
  void sqlServerAssignmentHead(const ModelSqlServerScalarAssignment &assignment);

  void name(const std::vector<std::string> &parts, bool allowOmittedSchema = false) {
    if (parts.empty())
      fail("missing qualified name", DiagnosticCode::InvalidQueryShape);
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i)
        put(".");
      if (allowOmittedSchema && i == 1 && parts.size() == 3 && parts[i].empty()) continue;
      identifier(parts[i]);
    }
  }
  std::string collationName(const std::vector<std::string> &parts) const;
  bool numeric(std::string_view value) const;

  bool signedNumeric(std::string_view value) const {
    if (!value.empty() && (value.front() == '+' || value.front() == '-')) value.remove_prefix(1);
    return numeric(value);
  }
  void literal(const std::string &value, bool unicode = false);

  void mySqlLiteralPrefix(std::string_view spelling, bool binaryLiteral) {
    if (spelling.empty()) return;
    if (!mysql() || program.sourceDialect != dialect || mySqlLiteralCharacterSet(spelling).empty() ||
        (binaryLiteral && spelling == "N"))
      fail("character-set introducer requires its native MySQL dialect");
    put(std::string(spelling));
    if (binaryLiteral) put(" ");
  }

  void firebirdLiteralPrefix(const std::shared_ptr<const FirebirdLiteralCharset> &charset) {
    if (!charset) return;
    if (!firebird() || program.sourceDialect != dialect || !validFirebirdCharsetName(charset->name))
      fail("Firebird character-set introducer requires its native dialect");
    put("_");
    put(charset->name);
    put(" ");
  }

  template <class T, class Emit>
  void separated(const std::vector<T> &values, Emit emit) {
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i)
        put(", ");
      emit(values[i]);
    }
  }

  const ModelStatement &query(QueryId id) const {
    if (!id || id > program.queries.size())
      fail("invalid query reference", DiagnosticCode::InvalidQueryShape);
    return program.queries[id - 1];
  }

  const ModelExpression &expression(const ModelStatement &q, ExprId id) const {
    if (!id || id >= q.expressions.size())
      fail("invalid expression reference", DiagnosticCode::InvalidQueryShape);
    return q.expressions[id];
  }
  bool operatorAllowed(const std::string &op) const;

  static int portableBinaryPriority(std::string_view op) {
    if (op == "OR") return 1;
    if (op == "AND") return 2;
    if (op == "=" || op == "<>" || op == "<" || op == ">" ||
        op == "<=" || op == ">=") return 3;
    if (op == "+" || op == "-") return 4;
    if (op == "*" || op == "/" || op == "//" || op == "%" || op == "DIV") return 5;
    return 0;
  }

  void expressionQuery(QueryId id) {
    if (!subqueries) {
      statement(id);
      return;
    }
    const auto rendered=subqueries(id);
    if (!rendered || rendered->empty())
      fail("expression subquery has no accepted relational input",DiagnosticCode::InvalidQueryShape);
    put(*rendered);
  }
  struct ExpressionAction {
    ExprId id = 0;
    std::string text;
    QueryId query = 0;
    ExprId cast = 0;
    bool noOuter = false;
  };

  bool sameWindow(const WindowSpec &a,const WindowSpec &b) const {
    if(a.partitions!=b.partitions || a.ordering.size()!=b.ordering.size() || a.frameUnit!=b.frameUnit ||
       a.between!=b.between || a.start!=b.start || a.end!=b.end || a.exclusion!=b.exclusion) return false;
    for(std::size_t i=0;i<a.ordering.size();++i)
      if(a.ordering[i].descending!=b.ordering[i].descending || a.ordering[i].nulls!=b.ordering[i].nulls ||
         a.ordering[i].explicitAscending!=b.ordering[i].explicitAscending) return false;
    return true;
  }
  bool sourceWindowMatches(const ModelStatement &q,const WindowSpec &resolved,
                           const std::vector<ExprId> &keys,const WindowSource &source,
                           std::size_t definitionLimit);
  std::vector<ExpressionAction> windowSequence(const WindowSpec &spec,
                    const std::vector<ExprId> &keys,const std::string &reference={});
  void namedWindowClause(const ModelStatement &q);
  void expr(const ModelStatement &q, ExprId root, ExpressionRoot position = ExpressionRoot::Default);

  void integerLiteral(const ModelStatement &q, ExprId id) {
    const auto *e = &expression(q, id);
    if (e->kind == ExprKind::Unary && (e->value == "+" || e->value == "-") &&
        e->operands.size() == 1) {
      put(e->value);
      e = &expression(q, e->operands[0]);
    }
    if (e->kind != ExprKind::Number || e->value.empty() ||
        e->value.find_first_not_of("0123456789") != std::string::npos)
      fail("sequence/identity option requires a signed integer literal");
    put(e->value);
  }

  void partitionSelection(const ModelTable &table) {
    if (table.partitionSelection.empty()) return;
    if ((dialect != Dialect::MySQL && dialect != Dialect::TiDB && dialect != Dialect::Oracle) ||
        program.sourceDialect != dialect)
      fail("partition selection requires explicit mapping for this target");
    put(" PARTITION (");
    separated(table.partitionSelection, [&](const auto &entry) { identifier(entry); });
    put(")");
  }
  void cockroachTableHints(const BasicCockroachTableHints<std::string> &hints);
  void tableName(const ModelTable &table, bool partitionAfterAlias = false, bool writeTarget = false);
  void indexHints(const ModelTable &table);
  void sqlServerTableHints(const ModelTable &table);
  void transaction(const ModelStatement &q);
  void prepared(const ModelStatement &q);

  void role(const ModelStatement &q) {
    if (!q.role || dialect != Dialect::MySQL || program.sourceDialect != dialect)
      fail("role controls require the original MySQL account semantics");
    const auto &command = *q.role;
    const bool accountDefault = command.scope == RoleScope::AccountDefault;
    put(accountDefault ? "SET DEFAULT ROLE " : "SET ROLE ");
    mySqlRoleSelection(command.mode, command.roles);
    if (accountDefault) {
      put(" TO ");
      mySqlAccounts(command.recipients);
    }
  }

  void mySqlAccount(const RoleAccount &account) {
    if (account.currentUser) {
      put("CURRENT_USER");
      return;
    }
    literal(account.name);
    if (account.host) {
      put("@");
      literal(*account.host);
    }
  }

  void mySqlAccounts(const std::vector<RoleAccount> &accounts) {
    separated(accounts, [&](const RoleAccount &account) { mySqlAccount(account); });
  }
  void mySqlRoleSelection(RoleMode mode, const std::vector<RoleAccount> &roles);
  void mySqlAccountAuthentication(const MySqlAuthentication &auth);

  void mySqlPasswordChangeOptions(const MySqlAuthentication &auth) {
    if (auth.priorPassword) {
      put(" REPLACE ");
      literal(*auth.priorPassword);
    }
    if (auth.retainPassword) put(" RETAIN CURRENT PASSWORD");
  }
  void mySqlSetPassword(const MySqlAccountManagement &command);
  void mySqlFactorChange(const MySqlFactorChange &change);
  void mySqlAccountManagement(const ModelStatement &q);
  void mySqlReplicationControl(const ModelStatement &q);
  void oracleStorageCommand(const ModelStatement &query);
  void table(const ModelStatement &q, std::size_t index);
  void rowMatch(const ModelRowMatch &match);
  void postgresTransformSource(const ModelTable &table,std::string_view alias,std::size_t width);
  void postgresPivot(const ModelStatement &query,const ModelTable &table);
  void postgresUnpivot(const ModelStatement &query,const ModelTable &table);
  void unpivot(const ModelStatement &query,const ModelUnpivot &unpivot);
  void pivot(const ModelStatement &q, const ModelPivot &pivot);

  void postgresJsonFormat(PostgresJsonFormat format) {
    if (format == PostgresJsonFormat::Default) return;
    put(" FORMAT JSON");
    if (format == PostgresJsonFormat::JsonUtf8) put(" ENCODING UTF8");
  }
  void postgresJsonResponse(const ModelStatement &q, const PostgresJsonBehavior &behavior, const char *event);
  void postgresJsonColumns(const ModelStatement &q,
      const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &columns,
      std::size_t depth);
  void jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string,std::vector<std::string>>> &columns,
                        std::size_t depth);
  void relation(const ModelStatement &q, RelationId root);
  void projections(const ModelStatement &q,
                   const std::vector<ModelProjection> &projections);
  void assignments(const ModelStatement &q,
                   const std::vector<Assignment> &assignments);
  void order(const ModelStatement &q);
  void where(const ModelStatement &q);
  void exasolSkyline(const ModelStatement &q);
  void sqlServerCursor(const ModelStatement &q);
  void returning(const ModelStatement &q);
  void target(const ModelStatement &q, bool withAlias = true);
  void mySqlFileFormat(const MySqlFileFormat &format);

  void mySqlFileOutput(const ModelStatement &q, MySqlFileOutputPlacement placement) {
    if (!q.ext().mysqlFileOutput) return;
    const auto &output = *q.ext().mysqlFileOutput;
    const auto destination = (q.setOperation || q.ext().mySqlQueryGroup) && output.placement == MySqlFileOutputPlacement::Projection
        ? MySqlFileOutputPlacement::Trailing : output.placement;
    if (destination != placement) return;
    put(output.dumpFile ? " INTO DUMPFILE " : " INTO OUTFILE ");
    literal(output.filePath);
    if (!output.dumpFile) mySqlFileFormat(output.format);
  }
  void mySqlVariableDestination(const ModelStatement &q, MySqlIntoPlacement placement);
  void mySqlLoadData(const ModelStatement &q);
  void top(const ModelStatement &q);

  int setPriority(SetKind kind) const {
    return kind == SetKind::Intersect && intersectBindsTighter(dialect) ? 20 : 10;
  }
  void mySqlTrailingLocks(const ModelStatement &q, std::size_t outerLocks);
  void setQuery(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into);
  void rankedDistinctSelection(const ModelStatement &q);
  void selectAssignment(const ModelStatement &q);
  void select(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into);
  void db2ReadOptions(const ModelStatement &q);
  void sqlServerOutput(const ModelStatement &q);

  void lockingRead(const ModelStatement &q, std::size_t outerLocks = 0) {
    if (q.ext().damengReadOnly) {
      if (targetExtension != SqlExtension::Dameng || program.sourceExtension != targetExtension ||
          q.kind != StatementKind::Select || !q.rowLocks.empty())
        fail("FOR READ ONLY requires Dameng cursor semantics");
      put(" FOR READ ONLY");
    }
    if (outerLocks > q.rowLocks.size())
      fail("invalid MySQL locking suffix", DiagnosticCode::InvalidQueryShape);
    emitRowLocks(q.rowLocks, 0, q.rowLocks.size() - outerLocks);
  }
  void emitRowLocks(const std::vector<ModelRowLock> &locks, std::size_t begin, std::size_t end);
  void firebirdSelectPrefix(const ModelStatement &q);
  void pagination(const ModelStatement &q);
  void insert(const ModelStatement &q);
  void conflictArm(const ModelStatement &q, const ModelConflict &conflict);

  void identityOverride(IdentityOverride mode, bool defaults) {
    if (mode == IdentityOverride::None) return;
    if ((!pg() && !firebird() && dialect != Dialect::HsqlDb) || program.sourceDialect != dialect || defaults)
      fail("OVERRIDING requires native identity semantics");
    if (mode == IdentityOverride::System) put(" OVERRIDING SYSTEM VALUE");
    else if (mode == IdentityOverride::User) put(" OVERRIDING USER VALUE");
    else fail("unknown identity override mode", DiagnosticCode::InvalidQueryShape);
  }

  template <class Portion>
  void db2BusinessPortion(const ModelStatement &q, const Portion &portion) {
    if (!portion) return;
    if (!db2() || targetExtension != SqlExtension::None)
      fail("Db2 BUSINESS_TIME period writes require native application-time semantics");
    put(" FOR PORTION OF BUSINESS_TIME FROM ");
    expr(q, portion->from);
    put(" TO ");
    expr(q, portion->to);
  }
  void update(const ModelStatement &q);
  void deleteStatement(const ModelStatement &q);

  void writeValues(const ModelStatement &q) {
    if (q.rows.empty()) fail("VALUES has no rows", DiagnosticCode::InvalidQueryShape);
    put(" VALUES ");
    separated(q.rows, [&](const auto &row) {
      put("(");
      separated(row, [&](auto value) { expr(q, value); });
      put(")");
    });
  }
  void h2KeyedMerge(const ModelStatement &q);
  void sqlServerStatisticsOptions(const std::vector<SqlServerStatisticsOption> &options);

  const OracleCollectionMethodSpec &nativeOracleCollectionMethod(OracleCollectionMethod method, bool procedure) {
    const auto *spec = oracleCollectionMethodSpec(method);
    if (!oracle() || program.sourceDialect != Dialect::Oracle || targetExtension != SqlExtension::None ||
        program.sourceExtension != SqlExtension::None || !spec || spec->procedure() != procedure)
      fail("collection methods require native Oracle PL/SQL");
    return *spec;
  }
  void oracleErrorLogging(const ModelStatement &q);
  void merge(const ModelStatement &q);
  void starRocksView(const ModelStatement &, const ModelDdl &);
  void ddl(const ModelStatement &);
  void postgresPrivilege(const ModelStatement &);
  void postgresSearchPathSetting(const PgSearchPath &);
  void postgresParameterSetting(const PgRuntimeSetting &);
  void postgresPersistedSetting(const PgRoleSetting &);
  void postgresNamespace(const ModelStatement &, const ModelDdl &);
  void postgresRole(const ModelStatement &);
  void postgresForeignData(const ModelStatement &);
  void postgresEventTrigger(const ModelStatement &);
  void postgresForeignOptions(const std::vector<PgForeignOption> &, bool leadingSpace = true);
  void oraclePrivilege(const ModelStatement &);
  void mySqlPrivilege(const ModelStatement &);
  void sqlServerPermission(const ModelStatement &);
  void postgresRepack(const ModelStatement &);
  void postgresReindex(const ModelStatement &);
  void postgresPublication(const ModelStatement &);
  void postgresSubscription(const ModelStatement &);
  void postgresPartitionBounds(const ModelStatement &, const PgPartitionBounds &);
  void oraclePartition(const ModelStatement &, const BasicOraclePartitionSpec<std::string> &);
  void oraclePartitionValues(const ModelStatement &, const std::vector<std::vector<OraclePartitionBound>> &, bool grouped);
  void oraclePartitionDescriptor(const ModelStatement &, const OraclePartitionDescriptor<std::string> &,
                                 bool subpartition, bool grouped);
  void oraclePartitionOperation(const ModelStatement &,
                                const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &);
  void postgresWalWait(const ModelStatement &);
  void postgresRoutineIdentity(const BasicRoutineIdentity<std::string, std::vector<std::string>> &);
  void oracleIndexOptions(const ModelOracleIndex &);
  void oracleViewKey(const BasicOracleViewKey<std::string> &);
  void oracleMaterializedOptions(const ModelOracleView &);
  void oracleDomainIndex(const ModelStatement &,
                         const BasicOracleDomainIndex<std::string, std::vector<std::string>> &);

  void writeIsolation(const ModelStatement &q) {
    if (!q.ext().db2WriteIsolation) return;
    const auto level = db2IsolationName(*q.ext().db2WriteIsolation->level);
    if (level.empty()) fail("invalid Db2 write isolation level", DiagnosticCode::InvalidQueryShape);
    put(" WITH ");
    put(level);
  }


public:
  Printer(const ModelProgram &p,Dialect d,GenerationOptions opts,ExpressionColumnResolver resolver={},
          ExpressionQueryResolver queries={})
      : Printer(p, DialectProfile{d}, std::move(opts), std::move(resolver), std::move(queries)) {}

  Printer(const ModelProgram &p, DialectProfile target, GenerationOptions opts,
          ExpressionColumnResolver resolver = {}, ExpressionQueryResolver queries = {})
      : program(p), dialect(target.dialect), targetExtension(target.extension),
        options(std::move(opts)), columns(std::move(resolver)), subqueries(std::move(queries)) {}
  // Native cast examples can be emitted without resolving a FROM or
  // translating query clauses. Keep the rest of OLAP SELECT gated.
  bool dorisCastProjection(const ModelStatement &q);
  enum class StmtDispatch : std::uint8_t { Unhandled, Handled, ReturnEarly };
  StmtDispatch printStatementControl(const ModelStatement &q, QueryId id, std::size_t outerLocks, const ModelDdl *into);
  StmtDispatch printStatementExtended(const ModelStatement &q, QueryId id, std::size_t outerLocks, const ModelDdl *into);
  void statement(QueryId id, std::size_t outerLocks = 0, const ModelDdl *into = nullptr);

  void checkSourceHints() {
    if (program.polarDbHints.empty()) return;
    origin = program.polarDbHints.front();
    fail("SQL generation cannot preserve PolarDB optimizer hints");
  }
  GeneratedSql runExpression(QueryId queryId, ExprId value);

  GeneratedSql runType(const BasicTypeSpec<std::vector<std::string>> &spec) {
    GeneratedSql result;
    try {
      type(spec);
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, spec.origin, e.message});
    }
    return result;
  }
  GeneratedSql run();
  void postgresIndexOptions(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &, bool storage,
                            const CockroachIndexSyntax *shards = nullptr);
  void type(const BasicTypeSpec<std::vector<std::string>> &, std::size_t depth = 0);
  void duckDbMacro(const ModelStatement &, const ModelDdl &);
  void sqlServerLocalTableDefinition(const ModelStatement &, const ModelDdl &);
  void column(const ModelStatement &,
              const BasicColumnSpec<std::string, std::vector<std::string>> &,
              bool allowMissingType = false);
  void
  constraint(const ModelStatement &,
             const BasicConstraint<std::string, std::vector<std::string>> &,
             bool inlineColumn = false);
  void sequence(const ModelStatement &, const ModelDdl &);
  void distributionOptions(const ModelDdl &, bool alter = false);
  void tablePartition(const ModelStatement &, const BasicTablePartition<std::string> &);
  void partitionDefinitions(const ModelStatement &, const std::vector<PartitionDefinition<std::string>> &,
                            PartitionMethod, std::size_t width, bool allowSubpartitions);
  void dorisProperties(const std::vector<std::pair<std::string, std::string>> &properties,
                       bool includeKeyword = true);
  void dorisLayout(const BasicOlapLayout<std::string> &layout);
  void damengStorage(const BasicDamengStorage<std::string> &);
  void tableOptions(const ModelStatement &, const ModelDdl &);
  void trinoDdl(const ModelStatement &, const ModelDdl &);
  void tiDbTtlOptions(const ModelStatement &, const BasicTiDbTtl<std::string> &);
  void printDialectAstStatement(const ModelStatement &q);
};

} // namespace quesail::sql::compiler::printer_detail
