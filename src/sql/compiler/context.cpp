#include "parser.hpp"
#include "local_scope.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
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
  return dialectParserTraits(dialect).allowsDerivedColumnAliases;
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
ParseArena::ParseArena() : identifiers_(1), expressions_(1) {}
IdentifierId ParseArena::intern(std::string value) {
  const auto found = identifierIds_.find(value);
  if (found != identifierIds_.end())
    return found->second;
  const auto id = static_cast<IdentifierId>(identifiers_.size());
  identifiers_.push_back(std::move(value));
  identifierIds_.emplace(identifiers_.back(), id);
  return id;
}
const std::string &ParseArena::identifier(IdentifierId id) const {
  return identifiers_.at(id);
}
ExprId ParseArena::add(Expr node) {
  expressions_.push_back(std::move(node));
  return static_cast<ExprId>(expressions_.size() - 1);
}
Expr &ParseArena::mutableExpression(ExprId id) { return expressions_.at(id); }
const Expr &ParseArena::expression(ExprId id) const {
  return expressions_.at(id);
}
QueryId ParseArena::addQuery(SelectStatement query) {
  queries_.push_back(std::move(query));
  return static_cast<QueryId>(queries_.size());
}
const SelectStatement &ParseArena::query(QueryId id) const {
  return queries_.at(id - 1);
}
ParseArena &ensureParseArena(Compilation &c) {
  if (!c.parseArena_) c.parseArena_ = std::make_shared<ParseArena>();
  return *c.parseArena_;
}
const ParseArena *tryParseArena(const Compilation &c) noexcept {
  return c.parseArena_.get();
}
const ParseArena &requireParseArena(const Compilation &c) {
  if (!c.parseArena_)
    throw std::logic_error("ParseArena has already been released or was never allocated");
  return *c.parseArena_;
}
void releaseParseArena(Compilation &c) noexcept {
  c.parseArena_.reset();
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
  const auto traits = dialectParserTraits(d);
  if (quoted && traits.quotedIdentPreservesCase)
    return value;
  if (traits.unquotedIdentFoldsUpper)
    return asciiUpper(value);
  if (traits.unquotedIdentFoldsLower)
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
  case StatementKind::DialectAdminDdl:
    return "DIALECT_ADMIN_DDL";
  case StatementKind::DialectGrant:
    return "DIALECT_GRANT";
  case StatementKind::DialectMaintenance:
    return "DIALECT_MAINTENANCE";
  case StatementKind::DialectSession:
    return "DIALECT_SESSION";
  case StatementKind::DialectDataTransfer:
    return "DIALECT_DATA_TRANSFER";
  case StatementKind::DialectDml:
    return "DIALECT_DML";
  case StatementKind::DialectDynamicExec:
    return "DIALECT_DYNAMIC_EXEC";
  case StatementKind::DialectExplain:
    return "DIALECT_EXPLAIN";
  case StatementKind::RoutineBlock:
    return "ROUTINE_BLOCK";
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

std::unique_ptr<Compilation> parseSyntaxWithCstEvents(
    Dialect dialect, std::string sql, LanguageOptions options,
    cst::ParserCstEventRecorder *cstRecorder) {
  if (sql.size() > options.limits.sourceBytes) {
    auto out = std::make_unique<Compilation>(dialect, "", options, "<cst-syntax>");
    out->report(DiagnosticCode::ResourceLimit, {}, "source byte limit exceeded");
    return out;
  }
  auto out = std::make_unique<Compilation>(dialect, std::move(sql), options, "<cst-syntax>");
  out->names.dialect = dialect;
  try {
    checkStop(*out);
    lex(*out);
    std::unique_ptr<Parser> parser;
    if (out->diagnostics.empty()) {
      parser = createParser(*out);
      parser->setCstEventRecorder(cstRecorder);
      parser->parse();
    }
    out->syntaxValid = out->diagnostics.empty();
    if (out->syntaxValid && parser && !parser->analysisDiagnostics().empty())
      out->diagnostics = parser->analysisDiagnostics();
  } catch (const CompilationAborted &) {
    out->syntaxValid = false;
  }
  releaseParseArena(*out);
  return out;
}

const std::string &compilationIdent(const Compilation &c, IdentifierId id) { return requireParseArena(c).identifier(id); }

void NameResolutionContext::configureSqlServerQueryNames(Dialect engine, const LanguageOptions &options) {
  if (dialectSpecFor(engine).isFamily(DialectFamily::SqlServer) &&
      options.extension == SqlExtension::None &&
      options.sqlServerCaseSensitiveIdentifiers.has_value())
    sqlServerQueryCaseSensitive = options.sqlServerCaseSensitiveIdentifiers;
}
const Expr &compilationExpr(const Compilation &c, ExprId id) { return requireParseArena(c).expression(id); }
ExprId compilationAddExpr(Compilation &c, Expr node) { return ensureParseArena(c).add(std::move(node)); }
const std::string &Parser::astIdent(IdentifierId id) const { return requireParseArena(context_).identifier(id); }
IdentifierId Parser::astIntern(std::string value) { return ensureParseArena(context_).intern(std::move(value)); }
const Expr &Parser::astExpr(ExprId id) const { return requireParseArena(context_).expression(id); }
Expr &Parser::astExprMut(ExprId id) { return ensureParseArena(context_).mutableExpression(id); }
ExprId Parser::astAddExpr(Expr node) { return ensureParseArena(context_).add(std::move(node)); }
const SelectStatement &Parser::astQuery(QueryId id) const { return requireParseArena(context_).query(id); }
SelectStatement &Parser::astQueryMut(QueryId id) { return ensureParseArena(context_).queries_.at(id - 1); }
QueryId Parser::astAddQuery(SelectStatement query) { return ensureParseArena(context_).addQuery(std::move(query)); }
std::size_t Parser::astExprCount() const { const auto *a = tryParseArena(context_); return a ? a->size() : 0; }
std::size_t Parser::astQueryCount() const { const auto *a = tryParseArena(context_); return a ? a->queryCount() : 0; }

} // namespace quesail::sql::compiler
