#include "parser.hpp"
#include "local_scope.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <charconv>
#include <algorithm>
#include <array>
#include <limits>

namespace quesail::sql::compiler {
const std::vector<ExternalSymbol> &NameResolutionContext::localSymbols() const {
  return localScope ? localScope->symbols() : locals;
}
void NameResolutionContext::clearLocalSymbols() {
  locals.clear();
  localScope.reset();
}
std::string_view rowLockStrengthName(RowLockStrength strength) {
  switch (strength) {
  case RowLockStrength::Update: return "UPDATE";
  case RowLockStrength::Share: return "SHARE";
  case RowLockStrength::NoKeyUpdate: return "NO KEY UPDATE";
  case RowLockStrength::KeyShare: return "KEY SHARE";
  }
  return {};
}
std::string_view rowLockWaitName(RowLockWait wait) {
  switch (wait) {
  case RowLockWait::Wait: return "WAIT";
  case RowLockWait::NoWait: return "NOWAIT";
  case RowLockWait::SkipLocked: return "SKIP LOCKED";
  case RowLockWait::Forever: return "FOREVER";
  }
  return {};
}
std::string_view rowLockWaitUnitName(RowLockWaitUnit unit) {
  switch (unit) {
  case RowLockWaitUnit::Seconds: return "SECONDS";
  case RowLockWaitUnit::Milliseconds: return "MILLISECONDS";
  case RowLockWaitUnit::Microseconds: return "MICROSECONDS";
  }
  return {};
}
bool allowsDerivedColumnAliases(Dialect dialect) {
  if (dialect == Dialect::H2 || dialect == Dialect::Db2 || dialect == Dialect::Firebird || dialect == Dialect::Trino) return true;
  return dialect == Dialect::PostgreSQL || dialect == Dialect::MySQL || dialect == Dialect::SQLServer ||
         dialect == Dialect::Kylin || dialect == Dialect::Drill || dialect == Dialect::Druid || dialect == Dialect::Pinot || dialect == Dialect::Cubrid;
}
SourceBuffer::SourceBuffer(std::string text, std::string name)
    : text_(std::move(text)), name_(std::move(name)), lines_{0} {
  for (std::size_t i = 0; i < text_.size(); ++i) {
    if (text_[i] == '\r') {
      if (i + 1 < text_.size() && text_[i + 1] == '\n')
        ++i;
      lines_.push_back(i + 1);
    } else if (text_[i] == '\n')
      lines_.push_back(i + 1);
  }
}
std::string_view SourceBuffer::slice(SourceRange r) const {
  if (r.begin > r.end || r.end > text_.size())
    throw std::out_of_range("source range");
  return std::string_view(text_).substr(r.begin, r.end - r.begin);
}
SourcePosition SourceBuffer::position(std::size_t offset) const {
  offset = std::min(offset, text_.size());
  const auto line =
      std::upper_bound(lines_.begin(), lines_.end(), offset) - lines_.begin();
  return {static_cast<std::size_t>(line), offset - lines_[line - 1] + 1};
}
ASTContext::ASTContext() : identifiers_(1), expressions_(1) {}
IdentifierId ASTContext::intern(std::string value) {
  const auto found = identifierIds_.find(value);
  if (found != identifierIds_.end())
    return found->second;
  const auto id = static_cast<IdentifierId>(identifiers_.size());
  identifiers_.push_back(std::move(value));
  identifierIds_.emplace(identifiers_.back(), id);
  return id;
}
const std::string &ASTContext::identifier(IdentifierId id) const {
  return identifiers_.at(id);
}
ExprId ASTContext::add(Expr node) {
  expressions_.push_back(std::move(node));
  return static_cast<ExprId>(expressions_.size() - 1);
}
Expr &ASTContext::mutableExpression(ExprId id) { return expressions_.at(id); }
const Expr &ASTContext::expression(ExprId id) const {
  return expressions_.at(id);
}
QueryId ASTContext::addQuery(SelectStatement query) {
  queries_.push_back(std::move(query));
  return static_cast<QueryId>(queries_.size());
}
const SelectStatement &ASTContext::query(QueryId id) const {
  return queries_.at(id - 1);
}
Compilation::Compilation(Dialect d, std::string sql, LanguageOptions o,
                         std::string file)
    : dialect(d), options(o), source(std::move(sql), std::move(file)) {
  model.sourceDialect = d;
  model.sourceExtension = options.extension;
  model.mysqlNoBackslashEscapes = options.mysqlNoBackslashEscapes;
  model.mysqlPipesAsConcat = options.mysqlPipesAsConcat;
}
void Compilation::report(DiagnosticCode code, SourceRange range,
                         std::string message, std::string expected, std::string found) {
  // Keep at least one error even if a caller sets diagnostics=0.
  if (diagnostics.size() < std::max<std::size_t>(1, options.limits.diagnostics))
    diagnostics.push_back({code, range, std::move(message), std::move(expected), std::move(found)});
}
std::optional<bool> postgresBooleanOption(std::string_view value) {
  const auto word = asciiUpper(value);
  if (word == "1") return true;
  if (word == "0") return false;
  if (word.empty()) return {};
  for (auto affirmative : {std::string_view("TRUE"), std::string_view("YES")})
    if (affirmative.substr(0, word.size()) == word) return true;
  for (auto negative : {std::string_view("FALSE"), std::string_view("NO")})
    if (negative.substr(0, word.size()) == word) return false;
  if (word == "ON") return true;
  if (word == "OFF" || word == "OF") return false;
  return {};
}

std::string asciiUpper(std::string_view s) {
  std::string result(s);
  for (char &c : result)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return result;
}
std::string canonicalIdentifier(Dialect d, std::string value, bool quoted) {
  if (quoted && d != Dialect::Impala && d != Dialect::IoTDbTable && d != Dialect::VoltDb)
    return value;
  if (d == Dialect::Oracle || d == Dialect::H2 || d == Dialect::Db2 || d == Dialect::Firebird || d == Dialect::Snowflake ||
      d == Dialect::Kylin || d == Dialect::SapHana || d == Dialect::Phoenix || d == Dialect::Exasol || d == Dialect::KsqlDb || d == Dialect::Netezza || d == Dialect::VoltDb ||
      isIgniteSql(d) || isEmbeddedJavaSql(d))
    return asciiUpper(value);
  if (d == Dialect::PostgreSQL || d == Dialect::Informix || d == Dialect::Cassandra || d == Dialect::MonetDb || d == Dialect::CnosDb || isLakehouseSql(d) || isDataFusionSql(d) || d == Dialect::IoTDbTable)
    for (char &c : value)
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
  return value;
}
const char *transactionEffectName(TransactionEffect effect) {
  switch (effect) {
  case TransactionEffect::PreservesTransaction:
    return "preserves-transaction";
  case TransactionEffect::TransactionalDdl:
    return "transactional-ddl";
  case TransactionEffect::ImplicitCommit:
    return "implicit-commit";
  case TransactionEffect::NonTransactionalWithoutCommit:
    return "nontransactional-without-commit";
  case TransactionEffect::ForbiddenInTransaction:
    return "forbidden-in-transaction";
  case TransactionEffect::ExplicitControl:
    return "explicit-transaction-control";
  case TransactionEffect::Dynamic:
    return "depends-on-runtime-statement";
  }
  return "unknown";
}
const char *objectKindName(ObjectKind k) {
  switch (k) {
  case ObjectKind::Table:
    return "TABLE";
  case ObjectKind::View:
    return "VIEW";
  case ObjectKind::Index:
    return "INDEX";
  case ObjectKind::Schema:
    return "SCHEMA";
  case ObjectKind::Database:
    return "DATABASE";
  case ObjectKind::Sequence:
    return "SEQUENCE";
  case ObjectKind::TableGroup:
    return "TABLEGROUP";
  case ObjectKind::MaterializedView:
    return "MATERIALIZED VIEW";
  case ObjectKind::Column:
    return "COLUMN";
  case ObjectKind::LoadableFunction:
  case ObjectKind::Function:
    return "FUNCTION";
  case ObjectKind::Procedure:
    return "PROCEDURE";
  case ObjectKind::Routine:
    return "ROUTINE";
  case ObjectKind::Macro:
    return "MACRO";
  case ObjectKind::Type:
    return "TYPE";
  case ObjectKind::Timeseries:
    return "TIMESERIES";
  case ObjectKind::IgniteZone:
    return "ZONE";
  case ObjectKind::Projection:
    return "PROJECTION";
  case ObjectKind::Tablespace:
    return "TABLESPACE";
  }
  return "UNKNOWN";
}
const char *distributionOptionName(DistributionOptionKind kind) {
  switch (kind) {
  case DistributionOptionKind::ShardRowIdBits: return "SHARD_ROW_ID_BITS";
  case DistributionOptionKind::PreSplitRegions: return "PRE_SPLIT_REGIONS";
  case DistributionOptionKind::AutoRandomBase: return "AUTO_RANDOM_BASE";
  case DistributionOptionKind::PlacementPolicy: return "PLACEMENT POLICY";
  case DistributionOptionKind::TableGroup: return "TABLEGROUP";
  case DistributionOptionKind::Sharding: return "SHARDING";
  }
  return "";
}
ProceduralRecordField findProceduralRecordField(std::shared_ptr<const TableDefinition> owner,
    std::vector<std::string>::const_iterator first, std::vector<std::string>::const_iterator end,
    bool caseInsensitive) {
  while (owner && first != end) {
    const auto &name = *first++;
    const auto field = std::find_if(owner->columns.begin(), owner->columns.end(),
        [&](const auto &column) {
          return column.name == name || (caseInsensitive && asciiUpper(column.name) == asciiUpper(name));
        });
    if (field == owner->columns.end()) {
      const bool complete = owner->complete;
      return {std::move(owner), {}, nullptr, complete};
    }
    if (owner->nestedRecords) {
      const auto child = owner->nestedRecords->find(field->name);
      if (child != owner->nestedRecords->end()) {
        if (first == end) return {owner, child->second, &*field, false, true};
        owner = child->second;
        continue;
      }
    }
    if (first == end) return {std::move(owner), {}, &*field, false};
    const bool scalar = field->sqlType && field->sqlType->family != TypeFamily::Unknown;
    return {scalar ? std::move(owner) : nullptr, {}, nullptr, scalar};
  }
  return {};
}
bool oracleLocalRoutineMatches(const RoutineDefinition &routine, const std::vector<std::string> &name) {
  if (!routine.proceduralScope || name.empty() || routine.name != name.back()) return false;
  return name.size() == 1 ? routine.proceduralUnqualified
                         : name.size() == 2 && !routine.proceduralLabel.empty() && routine.proceduralLabel == name.front();
}
const char *tiDbRecoveryName(TiDbRecoveryAction action) {
  using Action = TiDbRecoveryAction;
  switch (action) {
  case Action::RecoverTable: return "RECOVER TABLE";
  case Action::RecoverJob: return "RECOVER TABLE BY JOB";
  case Action::FlashbackTable: return "FLASHBACK TABLE";
  case Action::FlashbackDatabase: return "FLASHBACK DATABASE";
  }
  return "";
}
const char *statementKindName(StatementKind k) {
  switch (k) {
  case StatementKind::Db2SetPath:
    return "SET PATH";
  case StatementKind::Db2SetSchema:
    return "SET SCHEMA";
  case StatementKind::DamengIdentityInsert:
    return "SET IDENTITY_INSERT";
  case StatementKind::AthenaUnload:
    return "UNLOAD";
  case StatementKind::AthenaRepairTable:
    return "MSCK REPAIR TABLE";
  case StatementKind::TrinoSession:
    return "TRINO SESSION";
  case StatementKind::Db2SetIsolation:
    return "SET CURRENT ISOLATION";
  case StatementKind::Db2SetLockTimeout:
    return "SET CURRENT LOCK TIMEOUT";
  case StatementKind::FirebirdSession:
    return "FIREBIRD SESSION";
  case StatementKind::OracleSession:
    return "ALTER SESSION";
  case StatementKind::PostgresSearchPath:
    return "POSTGRES SEARCH_PATH";
  case StatementKind::PostgresRuntimeSetting:
    return "POSTGRES SETTING";
  case StatementKind::PostgresListen:
    return "LISTEN";
  case StatementKind::PostgresNotify:
    return "NOTIFY";
  case StatementKind::PostgresUnlisten:
    return "UNLISTEN";
  case StatementKind::PostgresReindex:
    return "REINDEX";
  case StatementKind::PostgresCluster:
    return "CLUSTER";
  case StatementKind::PostgresPublication:
    return "PUBLICATION";
  case StatementKind::SpannerChangeStream:
    return "CHANGE STREAM";
  case StatementKind::PostgresSubscription:
    return "SUBSCRIPTION";
  case StatementKind::PostgresRepack:
    return "REPACK";
  case StatementKind::PostgresWalWait:
    return "WAIT FOR LSN";
  case StatementKind::Deny:
    return "DENY";
  case StatementKind::Grant:
    return "GRANT";
  case StatementKind::Revoke:
    return "REVOKE";
  case StatementKind::PostgresExtension:
    return "EXTENSION";
  case StatementKind::DorisCreateIndexPolicy:
    return "CREATE INVERTED INDEX";
  case StatementKind::DorisDropIndexPolicy:
    return "DROP INVERTED INDEX";
  case StatementKind::DorisBuildIndex:
    return "BUILD INDEX";
  case StatementKind::DorisCancelBuildIndex:
    return "CANCEL BUILD INDEX";
  case StatementKind::OlapMetadataRefresh:
    return "REFRESH";
  case StatementKind::RefreshMaterializedView:
    return "REFRESH MATERIALIZED VIEW";
  case StatementKind::MySqlSignal:
    return "SIGNAL";
  case StatementKind::InformixDatabaseSession:
    return "DATABASE";
  case StatementKind::UseSchema:
    return "USE SCHEMA";
  case StatementKind::MySqlDo:
    return "DO";
  case StatementKind::ClickHouseSet:
  case StatementKind::MySqlSetVariables:
  case StatementKind::SqlServerSet:
  case StatementKind::SqlServerAssignScalar:
    return "SET";
  case StatementKind::PinotSetOption:
    return "pinot-set-option";
  case StatementKind::H2SetMode:
    return "SET MODE";
  case StatementKind::MySqlNdbStorage:
    return "NDB DISK DATA";
  case StatementKind::SqlAnywhereSetOption:
    return "SET OPTION";
  case StatementKind::NetezzaMaintenance:
    return "NETEZZA MAINTENANCE";
  case StatementKind::SqlAnywhereVariable:
    return "VARIABLE";
  case StatementKind::DrillCommand:
    return "DRILL_COMMAND";
  case StatementKind::YdbDeclare:
    return "DECLARE";
  case StatementKind::SqlServerDeclareScalar:
    return "DECLARE";
  case StatementKind::PostgresRole:
    return "ROLE";
  case StatementKind::OracleSynonym:
    return "SYNONYM";
  case StatementKind::OracleDatabaseLink:
    return "DATABASE LINK";
  case StatementKind::PostgresForeignData:
    return "FOREIGN DATA";
  case StatementKind::PostgresEventTrigger:
    return "EVENT TRIGGER";
  case StatementKind::OracleStorage:
    return "TABLESPACE";
  case StatementKind::MySqlAccount:
    return "ACCOUNT";
  case StatementKind::MySqlReplication:
    return "REPLICATION";
  case StatementKind::MySqlLoadData:
    return "LOAD DATA";
  case StatementKind::TiDbRecovery:
    return "RECOVERY";
  case StatementKind::TiDbIndexAdvisor:
    return "RECOMMEND INDEX";
  case StatementKind::SqlServerUpdateStatistics:
    return "UPDATE STATISTICS";
  case StatementKind::SqlServerCreateStatistics:
    return "CREATE STATISTICS";
  case StatementKind::SqlServerDropStatistics:
    return "DROP STATISTICS";
  case StatementKind::PostgresStatistics:
    return "STATISTICS";
  case StatementKind::SqliteMaintenance:
    return "SQLITE MAINTENANCE";
  case StatementKind::Vacuum:
    return "VACUUM";
  case StatementKind::PostgresAnalyze:
    return "ANALYZE";
  case StatementKind::PostgresCheckpoint:
    return "CHECKPOINT";
  case StatementKind::LockTable:
    return "LOCK TABLE";
  case StatementKind::UnlockTables:
    return "UNLOCK TABLES";
  case StatementKind::MySqlHandler:
    return "HANDLER";
  case StatementKind::Explain:
    return "EXPLAIN";
  case StatementKind::Cursor:
    return "CURSOR";
  case StatementKind::DeclareTableVariable:
    return "DECLARE TABLE";
  case StatementKind::MultiInsert:
    return "INSERT";
  case StatementKind::RowPolicy:
    return "POLICY";
  case StatementKind::Trigger:
    return "TRIGGER";
  case StatementKind::TriggerSet:
    return "SET";
  case StatementKind::Package:
    return "PACKAGE";
  case StatementKind::Copy:
    return "COPY";
  case StatementKind::Pragma:
    return "PRAGMA";
  case StatementKind::Inspect:
    return "INSPECT";
  case StatementKind::Transaction:
    return "TRANSACTION";
  case StatementKind::Prepared:
    return "PREPARED";
  case StatementKind::Role:
    return "ROLE";
  case StatementKind::Call:
    return "CALL";
  case StatementKind::Merge:
    return "MERGE";
  case StatementKind::Select:
    return "SELECT";
  case StatementKind::Insert:
    return "INSERT";
  case StatementKind::Update:
    return "UPDATE";
  case StatementKind::Delete:
    return "DELETE";
  case StatementKind::Create:
    return "CREATE";
  case StatementKind::Alter:
    return "ALTER";
  case StatementKind::Drop:
    return "DROP";
  case StatementKind::Truncate:
    return "TRUNCATE";
  case StatementKind::Rename:
    return "RENAME";
  case StatementKind::Comment:
    return "COMMENT";
  }
  return "UNKNOWN";
}

const char *sqliteMaintenanceName(SqliteMaintenanceAction action) {
  switch (action) {
  case SqliteMaintenanceAction::Vacuum: return "VACUUM";
  case SqliteMaintenanceAction::Analyze: return "ANALYZE";
  case SqliteMaintenanceAction::Reindex: return "REINDEX";
  }
  return "";
}
const char *copyFormatName(CopyFormat format) {
  switch (format) {
  case CopyFormat::Text: return "text";
  case CopyFormat::Csv: return "csv";
  case CopyFormat::Binary: return "binary";
  case CopyFormat::Json: return "json";
  }
  return "";
}
const char *copyHeaderName(CopyHeader header) {
  switch (header) {
  case CopyHeader::Disabled: return "FALSE";
  case CopyHeader::Enabled: return "TRUE";
  case CopyHeader::Match: return "MATCH";
  }
  return "";
}
std::string_view mariaDbTriggerPredicateName(TriggerEvent event) {
  switch (event) {
  case TriggerEvent::Insert: return "INSERTING";
  case TriggerEvent::Update: return "UPDATING";
  case TriggerEvent::Delete: return "DELETING";
  case TriggerEvent::Truncate: return {};
  }
  return {};
}
const char *triggerEventName(TriggerEvent event) {
  switch (event) {
  case TriggerEvent::Insert: return "INSERT";
  case TriggerEvent::Update: return "UPDATE";
  case TriggerEvent::Delete: return "DELETE";
  case TriggerEvent::Truncate: return "TRUNCATE";
  }
  return "";
}
const char *triggerTimingName(TriggerTiming timing) {
  switch (timing) {
  case TriggerTiming::Default: return "";
  case TriggerTiming::Before: return "BEFORE";
  case TriggerTiming::After: return "AFTER";
  case TriggerTiming::InsteadOf: return "INSTEAD OF";
  }
  return "";
}
const char *vacuumOptionName(VacuumOptionKind option) {
  switch (option) {
  case VacuumOptionKind::Full: return "FULL";
  case VacuumOptionKind::Freeze: return "FREEZE";
  case VacuumOptionKind::Verbose: return "VERBOSE";
  case VacuumOptionKind::Analyze: return "ANALYZE";
  case VacuumOptionKind::DisablePageSkipping: return "DISABLE_PAGE_SKIPPING";
  case VacuumOptionKind::SkipLocked: return "SKIP_LOCKED";
  case VacuumOptionKind::IndexCleanup: return "INDEX_CLEANUP";
  case VacuumOptionKind::ProcessToast: return "PROCESS_TOAST";
  case VacuumOptionKind::Truncate: return "TRUNCATE";
  case VacuumOptionKind::Parallel: return "PARALLEL";
  case VacuumOptionKind::BufferUsageLimit: return "BUFFER_USAGE_LIMIT";
  }
  return "";
}
const char *vacuumIndexCleanupName(VacuumIndexCleanup value) {
  switch (value) {
  case VacuumIndexCleanup::Auto: return "AUTO";
  case VacuumIndexCleanup::Enabled: return "ON";
  case VacuumIndexCleanup::Disabled: return "OFF";
  }
  return "";
}
bool EngineVersion::operator==(const EngineVersion &other) const {
  return major == other.major && minor == other.minor && patch == other.patch && revision == other.revision;
}
bool EngineVersion::couldMeet(int requiredMajor, int requiredMinor, int requiredPatch, int requiredRevision) const {
  const std::array<std::optional<int>, 4> known{major, minor, patch, revision};
  const std::array required{requiredMajor, requiredMinor, requiredPatch, requiredRevision};
  for (std::size_t i = 0; i < known.size(); ++i) {
    if (!known[i]) return true;
    if (*known[i] != required[i]) return *known[i] > required[i];
  }
  return true;
}
std::optional<EngineVersion> parseEngineVersion(std::string_view version) {
  if (!version.empty() && (version.front() == 'v' || version.front() == 'V')) version.remove_prefix(1);
  std::array<std::optional<int>, 4> parts;
  for (auto &part : parts) {
    const auto dot = version.find('.');
    const auto number = version.substr(0, dot);
    if (number.empty() || number.front() < '0' || number.front() > '9') return {};
    int value = 0;
    const auto end = number.data() + number.size();
    const auto read = std::from_chars(number.data(), end, value);
    if (read.ptr != end || read.ec != std::errc{}) return {};
    part = value;
    if (dot == version.npos) {
      if (!*parts[0]) return {};
      return EngineVersion{*parts[0], parts[1], parts[2], parts[3]};
    }
    version.remove_prefix(dot + 1);
  }
  return {};
}
std::optional<MySqlVersion> parseMySqlVersion(std::string_view version) {
  const auto parsed = parseEngineVersion(version.substr(0, version.find_first_of("-+")));
  if (!parsed || !parsed->minor || parsed->revision) return {};
  return MySqlVersion{parsed->major, *parsed->minor, parsed->patch};
}
static std::unique_ptr<Compilation> compileSource(Dialect d, std::string sql,
                                     LanguageOptions options,
                                     const CatalogSnapshot *catalog,
                                     NameResolutionContext names,
                                     std::string file, NameCompletionProbe *probe,
                                     cst::ParserCstEventRecorder *cstRecorder = nullptr) {
  // SourceBuffer indexing must also be bounded before its allocation.
  if (sql.size() > options.limits.sourceBytes) {
    auto out = std::make_unique<Compilation>(d, "", options, std::move(file));
    out->report(DiagnosticCode::ResourceLimit, {},
                "source byte limit exceeded");
    return out;
  }
  if (d == Dialect::SQLServer || d == Dialect::H2 || d == Dialect::Drill)
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
      script->applyLanguageOptions(options);
  auto out = std::make_unique<Compilation>(d, std::move(sql), options,
                                           std::move(file));
  names.dialect = d;
  names.configureSqlServerQueryNames(d, options);
  setFabricWarehouseNamePolicy(names, options, catalog);
  if (options.extension == SqlExtension::EdbAdvancedServer && !names.edbCompatibility)
    names.edbCompatibility.emplace();
  if (options.extension == SqlExtension::Redshift && !names.redshiftSuperSettings)
    names.redshiftSuperSettings.emplace();
  out->names = names;
  try {
    checkStop(*out);
    lex(*out);
    std::unique_ptr<Parser> parser;
    if (out->diagnostics.empty()) {
      parser=createParser(*out);
      parser->setNameCompletionProbe(probe);
      parser->setCstEventRecorder(cstRecorder);
      parser->parse();
    }
    out->syntaxValid = out->diagnostics.empty();
    if (out->syntaxValid && parser && !parser->analysisDiagnostics().empty()) {
      // A complete grammar can still have invalid named-window relationships.
      // Do not publish a canonical model built from a failed expansion.
      out->diagnostics=parser->analysisDiagnostics();
      return out;
    }
    if (out->syntaxValid) {
      lowerAndAnalyze(*out, catalog, names);
      validateTypedDialectSemantics(*out);
      const auto exactSignedDomain=[](const SqlType &type,int dimensions) {
        return type.family==TypeFamily::Integer && type.unsignedInteger==false &&
            (type.bits==16 || type.bits==32 || type.bits==64) && type.arrayDimensions==dimensions &&
            type.opaqueName.empty() && type.flavor.empty();
      };
      if (out->diagnostics.empty() && d==Dialect::PostgreSQL)
        for (const auto &query:out->model) {
          checkStop(*out);
          for (const auto &table:query.tables) {
            if (table.postgresFunction!=PostgresRowFunction::Unnest) continue;
            const auto &source=out->model.at(table.query-1);
            const auto &call=source.expressions.at(source.projections.front().expression);
            const auto &argument=source.expressions.at(call.operands.front());
            const auto &type=out->model.types.get(argument.sqlType);
            const bool otherScalar = type.arrayDimensions == 1 && !type.structured &&
                ((type.family == TypeFamily::Boolean && type.flavor.empty()) ||
                 (type.family == TypeFamily::VarBinary && type.flavor == "BYTEA") ||
                 (type.family == TypeFamily::VarCharacter && type.flavor == "TEXT"));
            if ((type.family!=TypeFamily::Unknown && !exactSignedDomain(type,1) && !otherScalar) ||
                !type.opaqueName.empty() ||
                (call.routineResolved && (call.extraOrEmpty().routineSchema!="pg_catalog" ||
                 call.routineKind!=RoutineKind::TableFunction)))
              out->report(DiagnosticCode::UnsupportedSyntax,argument.origin,
                          "native UNNEST relation supports one signed integer, Boolean, BYTEA or TEXT array");
          }
          if (!out->options.calciteExtensions) continue;
          for (const auto &call:query.expressions) {
            if (call.kind!=ExprKind::Call || call.value!="withinDistinct") continue;
            const auto &row=query.expressions.at(call.operands.front());
            for (const auto key:row.operands) {
              const auto &expression=query.expressions.at(key);
              const auto &type=out->model.types.get(expression.sqlType);
              if (!exactSignedDomain(type,0))
                out->report(DiagnosticCode::UnsupportedSyntax,expression.origin,
                            "WITHIN DISTINCT requires verified signed integer keys");
            }
          }
        }
    }
  } catch (const CompilationAborted &) {
    out->syntaxValid = false;
    out->model.queries.clear();
    out->model.roots.clear();
  }
  return out;
}
std::unique_ptr<Compilation> compile(Dialect dialect, std::string sql,
                                     LanguageOptions options, const CatalogSnapshot *catalog,
                                     NameResolutionContext names, std::string file) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       std::move(file), nullptr);
}
std::unique_ptr<Compilation> compileWithCstEvents(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, cst::ParserCstEventRecorder *cstRecorder) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       "<cst-events>", nullptr, cstRecorder);
}
std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, NameCompletionProbe &probe) {
  auto compiled = compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                                "<completion>", &probe);
  const auto range = probe.oracleIteratorQuerySource;
  if (range.end > range.begin && range.end <= compiled->source.text().size()) {
    auto context = compiled->names;
    context.environment = SemanticEnvironment::Sql;
    context.localPolicy = LocalNamePolicy::PreferColumns;
    auto rowOptions = compiled->options;
    rowOptions.describeQueryOutput = true;
    auto row = compile(dialect, std::string(compiled->source.slice(range)), rowOptions, catalog, std::move(context));
    const auto &path = probe.oracleIteratorRecordPath;
    if (row->queryOutput)
      probe.oracleIteratorRecord = path.empty() ? row->queryOutput :
          findProceduralRecordField(row->queryOutput, path.begin(), path.end()).nested;
  }
  return compiled;
}
void checkStop(Compilation &c) {
  if (c.options.shouldStop && c.options.shouldStop()) {
    c.report(DiagnosticCode::Stopped, {}, "local analysis stopped");
    throw CompilationAborted{};
  }
}

bool ExpectedTokenSet::containsKeyword(std::string_view keyword) const {
  const std::string target = asciiUpper(keyword);
  return std::any_of(keywords.begin(), keywords.end(),
                     [&](const std::string &k) { return asciiUpper(k) == target; });
}

bool ExpectedTokenSet::containsSymbol(std::string_view symbol) const {
  return std::any_of(symbols.begin(), symbols.end(),
                     [&](const std::string &s) { return s == symbol; });
}

ExpectedTokenSet expectedTokensAtCursor(Dialect dialect,
                                        std::string sql,
                                        std::size_t byteOffset,
                                        LanguageOptions options) {
  options.expectedTokensCursor = byteOffset;
  auto comp = compile(dialect, std::move(sql), std::move(options), nullptr, {});
  return comp ? comp->expectedTokens : ExpectedTokenSet{byteOffset};
}

std::optional<char> convertFullwidthSqlPunctuation(Dialect dialect,
                                                   std::string_view prefixSql,
                                                   std::string_view fullwidthUtf8,
                                                   LanguageOptions options) {
  auto mapFullwidth = [](std::string_view u8) -> std::optional<char> {
    if (u8 == "\xEF\xBC\x9B") return ';'; // ；
    if (u8 == "\xEF\xBC\x8C") return ','; // ，
    if (u8 == "\xEF\xBC\x88") return '('; // （
    if (u8 == "\xEF\xBC\x89") return ')'; // ）
    if (u8 == "\xEF\xBC\x9D") return '='; // ＝
    if (u8 == "\xEF\xBC\x9C") return '<'; // ＜
    if (u8 == "\xEF\xBC\x9E") return '>'; // ＞
    if (u8 == "\xEF\xBC\x9A") return ':'; // ：
    if (u8 == "\xE2\x80\x98" || u8 == "\xE2\x80\x99") return '\''; // ‘ ’
    if (u8 == "\xE2\x80\x9C" || u8 == "\xE2\x80\x9D") return '"';  // “ ”
    return std::nullopt;
  };
  const auto asciiOpt = mapFullwidth(fullwidthUtf8);
  if (!asciiOpt || prefixSql.empty() || prefixSql.size() > 512 * 1024)
    return std::nullopt;
  const char ascii = *asciiOpt;

  if (ascii == '\'' || ascii == '"') {
    auto asciiUpperWord = [](std::string_view v) {
      std::string out(v);
      for (char &ch : out)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      return out;
    };
    auto isAsciiWord = [](const Token &t) {
      if (t.kind != TokenKind::Word || t.value.empty())
        return false;
      const unsigned char head = static_cast<unsigned char>(t.value.front());
      if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
        return false;
      return std::all_of(t.value.begin(), t.value.end(), [](unsigned char ch) {
        return ch < 128;
      });
    };
    auto isStarterWord = [&](const Token &t) {
      if (t.kind == TokenKind::Symbol && t.value == "(") return true;
      if (!isAsciiWord(t)) return false;
      const std::string up = asciiUpperWord(t.value);
      static const std::array<std::string_view, 18> starters{
          "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
          "DROP", "SHOW", "EXPLAIN", "SET", "CALL", "EXEC", "EXECUTE", "VALUES",
          "WHERE", "CASE"};
      return std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end();
    };
    // Case 1: Opening quote in clean SQL code position.
    std::string openProbe;
    openProbe.reserve(prefixSql.size() + 1);
    openProbe.append(prefixSql);
    openProbe.push_back(';');
    LanguageOptions lexOpts = options;
    lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, openProbe.size() + 64);
    Compilation openComp(dialect, openProbe, lexOpts, "<input>");
    if (!lex(openComp, true).has_value() && !openComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = openComp.tokens.size(); i > 0; --i) {
        if (openComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && openComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          openComp.tokens[*endIdx].value == ";" &&
          openComp.tokens[*endIdx].range.begin == prefixSql.size()) {
        std::size_t stmtStart = 0;
        for (std::size_t i = *endIdx; i > 0; --i) {
          if (openComp.tokens[i - 1].kind == TokenKind::Symbol && openComp.tokens[i - 1].value == ";") {
            stmtStart = i;
            break;
          }
        }
        for (std::size_t i = stmtStart; i < *endIdx; ++i) {
          if (openComp.tokens[i].kind == TokenKind::Comment) continue;
          if (isStarterWord(openComp.tokens[i])) return ascii;
          break;
        }
        return std::nullopt;
      }
    }
    // Case 2: Closing quote for an already-open string/identifier token.
    std::string closeProbe;
    closeProbe.reserve(prefixSql.size() + 2);
    closeProbe.append(prefixSql);
    closeProbe.push_back(ascii);
    closeProbe.push_back(';');
    LanguageOptions closeOpts = options;
    closeOpts.limits.sourceBytes = std::max<std::size_t>(closeOpts.limits.sourceBytes, closeProbe.size() + 64);
    Compilation closeComp(dialect, closeProbe, closeOpts, "<input>");
    if (!lex(closeComp, true).has_value() && !closeComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = closeComp.tokens.size(); i > 0; --i) {
        if (closeComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && closeComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          closeComp.tokens[*endIdx].value == ";" &&
          closeComp.tokens[*endIdx].range.begin == prefixSql.size() + 1 &&
          closeComp.tokens[*endIdx].range.end == prefixSql.size() + 2) {
        return ascii;
      }
    }
    return std::nullopt;
  }

  std::string probe;
  probe.reserve(prefixSql.size() + 1);
  probe.append(prefixSql);
  probe.push_back(ascii);

  LanguageOptions lexOpts = options;
  lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, probe.size() + 64);
  Compilation probeComp(dialect, probe, lexOpts, "<input>");
  if (lex(probeComp, true).has_value() || probeComp.tokens.empty())
    return std::nullopt;

  std::optional<std::size_t> lastIdx;
  for (std::size_t idx = probeComp.tokens.size(); idx > 0; --idx) {
    if (probeComp.tokens[idx - 1].kind != TokenKind::End) {
      lastIdx = idx - 1;
      break;
    }
  }
  if (!lastIdx)
    return std::nullopt;
  const auto &lastTok = probeComp.tokens[*lastIdx];
  if (lastTok.kind != TokenKind::Symbol ||
      lastTok.range.end != prefixSql.size() + 1 ||
      lastTok.value.empty() ||
      lastTok.value.back() != ascii)
    return std::nullopt;
  if (ascii == ';' && lastTok.range.begin != prefixSql.size())
    return std::nullopt;

  std::size_t stmtStartIdx = 0;
  for (std::size_t idx = *lastIdx; idx > 0; --idx) {
    const auto &tok = probeComp.tokens[idx - 1];
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      stmtStartIdx = idx;
      break;
    }
  }

  std::optional<std::size_t> firstNonCommentIdx;
  std::optional<std::size_t> prevNonCommentIdx;
  std::size_t parenDepth = 0;
  std::size_t bracketDepth = 0;
  for (std::size_t idx = stmtStartIdx; idx < *lastIdx; ++idx) {
    const auto &tok = probeComp.tokens[idx];
    if (tok.kind == TokenKind::Comment)
      continue;
    if (!firstNonCommentIdx)
      firstNonCommentIdx = idx;
    prevNonCommentIdx = idx;
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      ++parenDepth;
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      if (parenDepth > 0) --parenDepth;
      if (bracketDepth > 0) --bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "[") {
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "]" && bracketDepth > 0) {
      --bracketDepth;
    }
  }
  if (!firstNonCommentIdx)
    return std::nullopt;

  auto asciiUpperWord = [](std::string_view v) {
    std::string out(v);
    for (char &ch : out)
      ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
  };
  auto isAsciiWord = [](const Token &t) {
    if (t.kind != TokenKind::Word || t.value.empty())
      return false;
    const unsigned char head = static_cast<unsigned char>(t.value.front());
    if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
      return false;
    return std::all_of(t.value.begin(), t.value.end(), [](unsigned char ch) {
      return ch < 128;
    });
  };
  auto isRecognizedSqlStarter = [&](const Token &t) {
    if (t.kind == TokenKind::Symbol && t.value == "(")
      return true;
    if (!isAsciiWord(t))
      return false;
    const std::string up = asciiUpperWord(t.value);
    static const std::array<std::string_view, 48> starters{
        "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
        "DROP", "TRUNCATE", "REPLACE", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "USE",
        "SET", "CALL", "EXEC", "EXECUTE", "BEGIN", "DECLARE", "GRANT", "REVOKE",
        "PRAGMA", "VACUUM", "ANALYZE", "OPTIMIZE", "FLUSH", "VALUES", "TABLE", "COPY",
        "LOAD", "IMPORT", "EXPORT", "LOCK", "UNLOCK", "COMMIT", "ROLLBACK", "SAVEPOINT",
        "PREPARE", "DEALLOCATE", "DO", "RETURN", "IF", "WHILE", "LOOP", "FOR"};
    if (std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end())
      return true;
    return up == "CASE" || up == "UPSERT" || up == "COMMENT" || up == "RENAME" ||
           up == "REFRESH" || up == "ATTACH" || up == "DETACH";
  };

  const Token &firstTok = probeComp.tokens[*firstNonCommentIdx];
  if (ascii == ';') {
    if (bracketDepth > 0)
      return std::nullopt;
    const auto firstTokenByte = firstTok.range.begin;
    if (firstTokenByte >= prefixSql.size())
      return std::nullopt;
    std::string stmtText;
    stmtText.reserve(prefixSql.size() - firstTokenByte + 1);
    stmtText.append(prefixSql.substr(firstTokenByte));
    stmtText.push_back(';');
    if (stmtText.size() > 64 * 1024)
      return std::nullopt;

    LanguageOptions parseOpts = options;
    parseOpts.limits.sourceBytes = 64 * 1024;
    parseOpts.limits.tokens = 8192;
    parseOpts.limits.nodes = 8192;
    parseOpts.limits.statements = 8;
    parseOpts.limits.diagnostics = 16;

    auto comp = compile(dialect, stmtText, std::move(parseOpts), nullptr, {});
    if (!comp)
      return std::nullopt;
    if (comp->syntaxValid)
      return ';';
    if (!isAsciiWord(firstTok) || comp->diagnostics.empty())
      return std::nullopt;
    const bool ok = std::all_of(comp->diagnostics.begin(), comp->diagnostics.end(), [&](const Diagnostic &d) {
      return d.code == DiagnosticCode::UnsupportedSyntax ||
             d.code == DiagnosticCode::UnsupportedVersion ||
             d.range.begin >= stmtText.size();
    });
    return ok ? std::optional<char>(';') : std::nullopt;
  }

  if (!isRecognizedSqlStarter(firstTok))
    return std::nullopt;

  if (ascii == ')') {
    return parenDepth > 0 ? std::optional<char>(')') : std::nullopt;
  }

  if (ascii == ':') {
    if (lastTok.value == "::")
      return ':';
    if (prevNonCommentIdx) {
      const Token &prev = probeComp.tokens[*prevNonCommentIdx];
      if ((prev.kind == TokenKind::Word || prev.kind == TokenKind::Identifier ||
           (prev.kind == TokenKind::Symbol && prev.value == ")")) &&
          prev.range.end == prefixSql.size())
        return ':';
      if (prev.kind == TokenKind::Symbol) {
        const std::string_view sv = prev.value;
        if (sv == "=" || sv == "(" || sv == "," || sv == "+" || sv == "-" ||
            sv == "*" || sv == "/" || sv == "<" || sv == ">" || sv == "<=" ||
            sv == ">=" || sv == "<>" || sv == "!=" || sv == ":=")
          return ':';
      } else if (prev.kind == TokenKind::Word) {
        const std::string up = asciiUpperWord(prev.value);
        if (up == "WHERE" || up == "AND" || up == "OR" || up == "VALUES" ||
            up == "SET" || up == "IN" || up == "LIKE" || up == "ILIKE" ||
            up == "LIMIT" || up == "OFFSET" || up == "HAVING" || up == "ON" ||
            up == "WHEN" || up == "THEN" || up == "ELSE" || up == "RETURN")
          return ':';
      }
    }
    return std::nullopt;
  }

  return ascii;
}

bool shouldConvertFullwidthSemicolon(Dialect dialect,
                                     std::string_view prefixSql,
                                     LanguageOptions options) {
  return convertFullwidthSqlPunctuation(dialect, prefixSql, "\xEF\xBC\x9B", std::move(options)) == ';';
}

bool isInsideSqlOpaqueToken(Dialect dialect,
                            std::string_view prefixSql,
                            LanguageOptions options) {
  if (prefixSql.empty() || prefixSql.size() > 512 * 1024)
    return false;
  std::string probe;
  probe.reserve(prefixSql.size() + 1);
  probe.append(prefixSql);
  probe.push_back(';');
  LanguageOptions lexOpts = std::move(options);
  lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, probe.size() + 64);
  Compilation comp(dialect, probe, lexOpts, "<input>");
  if (lex(comp, true).has_value() || comp.tokens.empty())
    return true;
  for (std::size_t i = comp.tokens.size(); i > 0; --i) {
    const auto &tok = comp.tokens[i - 1];
    if (tok.kind == TokenKind::End) continue;
    return !(tok.kind == TokenKind::Symbol && tok.value == ";" &&
             tok.range.begin == prefixSql.size() && tok.range.end == prefixSql.size() + 1);
  }
  return true;
}

std::vector<SourceRange> computeAstSelectionChain(Dialect dialect,
                                                  const std::string &sql,
                                                  SourceRange selection,
                                                  LanguageOptions options) {
  if (sql.empty()) return {};
  selection.begin = std::min(selection.begin, sql.size());
  selection.end = std::min(selection.end, sql.size());
  if (selection.end < selection.begin) std::swap(selection.begin, selection.end);

  options.limits.sourceBytes = std::max<std::size_t>(options.limits.sourceBytes, sql.size() + 64);
  options.limits.tokens = std::max<std::size_t>(options.limits.tokens, 32768);
  options.limits.statements = std::max<std::size_t>(options.limits.statements, 64);
  auto comp = compile(dialect, sql, std::move(options), nullptr, {});
  if (!comp) return {{0, sql.size()}};

  std::vector<SourceRange> candidates;
  auto pushRange = [&](SourceRange r) {
    if (r.begin < r.end && r.end <= sql.size() &&
        r.begin <= selection.begin && selection.end <= r.end) {
      candidates.push_back(r);
    }
  };

  for (const auto &tok : comp->tokens) {
    if (tok.kind != TokenKind::End)
      pushRange(tok.range);
  }

  // Enclosing parenthesized spans from lexical structure.
  std::vector<std::size_t> parenStack;
  for (const auto &tok : comp->tokens) {
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      parenStack.push_back(tok.range.begin);
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")" && !parenStack.empty()) {
      const std::size_t openPos = parenStack.back();
      parenStack.pop_back();
      pushRange({openPos, tok.range.end});
      if (openPos + 1 < tok.range.begin)
        pushRange({openPos + 1, tok.range.begin});
    }
  }

  // Statement span around selection delimited by top-level semicolons.
  {
    std::size_t stmtBegin = 0;
    std::size_t stmtEnd = sql.size();
    bool sawBegin = false;
    for (const auto &tok : comp->tokens) {
      if (tok.kind == TokenKind::End) break;
      if (tok.kind == TokenKind::Symbol && tok.value == ";") {
        if (tok.range.end <= selection.begin) {
          stmtBegin = tok.range.end;
          sawBegin = true;
        } else if (tok.range.begin >= selection.end) {
          stmtEnd = tok.range.end;
          break;
        }
      }
    }
    (void)sawBegin;
    while (stmtBegin < stmtEnd && std::isspace(static_cast<unsigned char>(sql[stmtBegin])))
      ++stmtBegin;
    while (stmtEnd > stmtBegin && std::isspace(static_cast<unsigned char>(sql[stmtEnd - 1])))
      --stmtEnd;
    pushRange({stmtBegin, stmtEnd});
  }

  for (const auto &q : comp->model.queries) {
    pushRange(q.origin);
    for (const auto &e : q.expressions)
      pushRange(e.origin);
    for (const auto &t : q.tables)
      pushRange(t.sourceNameOrigin);
    for (const auto &w : q.namedWindows)
      pushRange(w.origin);
  }
  pushRange({0, sql.size()});

  std::sort(candidates.begin(), candidates.end(), [](const SourceRange &a, const SourceRange &b) {
    const auto la = a.end - a.begin;
    const auto lb = b.end - b.begin;
    if (la != lb) return la < lb;
    return a.begin < b.begin;
  });
  candidates.erase(std::unique(candidates.begin(), candidates.end(), [](const SourceRange &a, const SourceRange &b) {
    return a.begin == b.begin && a.end == b.end;
  }), candidates.end());

  const std::size_t selLen = selection.end - selection.begin;
  std::vector<SourceRange> chain;
  for (const auto &r : candidates) {
    if ((r.end - r.begin) > selLen)
      chain.push_back(r);
  }
  return chain;
}
} // namespace quesail::sql::compiler
