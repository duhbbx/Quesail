#pragma once
#include "doris_signature.hpp"
#include "olap_explain.hpp"
#include "sqlserver_query_hints.hpp"
#include "vitess_inspection.hpp"
#include "cockroach_hints.hpp"
#include "cockroach_explain.hpp"
#include "bounded_output.hpp"
#include "conversion_internal.hpp"
#include "firebird_session.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "postgres_explain.hpp"
#include "postgres_privileges.hpp"
#include "postgres_role.hpp"
#include "oracle_privileges.hpp"
#include "sqlserver_permissions.hpp"
#include "sqlserver_local_scalar.hpp"
#include "sqlserver_session.hpp"
#include "mysql_file_transfer.hpp"
#include "mysql_replication.hpp"
#include "parser.hpp"
#include "oracle_collection.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <array>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <utility>

namespace quesail::sql::compiler {
void dumpDdl(std::ostream &, const Compilation &, const DdlSyntax &);
void dumpDdl(std::ostream &, const Compilation &, const ModelDdl &);
void dumpTypeSpec(std::ostream &,const Compilation &,const BasicTypeSpec<QualifiedName> &);
void dumpTypeSpec(std::ostream &,const Compilation &,const BasicTypeSpec<std::vector<std::string>> &);
} // namespace quesail::sql::compiler

namespace quesail::sql::compiler::dump_detail {

inline void range(std::ostream &out, SourceRange r) {
  out << '[' << r.begin << ',' << r.end << ']';
}

inline std::string json(std::string_view text) {
  std::ostringstream out;
  out << '"';
  for (unsigned char c : text) {
    if (c == '"' || c == '\\')
      out << '\\' << char(c);
    else if (c < 32)
      out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(c)
          << std::dec;
    else
      out << char(c);
  }
  out << '"';
  return out.str();
}

template <typename T>
void numbers(std::ostream &out, const std::vector<T> &values) {
  out << '[';
  bool comma = false;
  for (auto value : values) {
    if (comma)
      out << ',';
    comma = true;
    out << value;
  }
  out << ']';
}

inline void strings(std::ostream &out, const std::vector<std::string> &values) {
  out << '[';
  bool comma = false;
  for (const auto &value : values) {
    if (comma)
      out << ',';
    comma = true;
    out << json(value);
  }
  out << ']';
}

inline void sqlTypeJson(std::ostream &out,const SqlType &type) {
  out << "{\"family\":" << json(typeFamilyName(type.family))
      << ",\"nullability\":" << json(nullabilityName(type.nullability))
      << ",\"timeZone\":" << json(timeZoneName(type.timeZone))
      << ",\"lengthUnit\":" << json(lengthUnitName(type.lengthUnit))
      << ",\"arrayDimensions\":" << type.arrayDimensions
      << ",\"sqliteAffinity\":" << (type.sqliteAffinity?"true":"false");
  auto number=[&](const char *key,const auto &value) {out<<",\""<<key<<"\":";if(value)out<<*value;else out<<"null";};
  if(type.family==TypeFamily::Interval) {
    out<<",\"intervalLeading\":"<<json(intervalFieldName(type.intervalLeading))
       <<",\"intervalTrailing\":"<<json(intervalFieldName(type.intervalTrailing))
       <<",\"intervalUnit\":"<<json(intervalUnitName(type.intervalUnit));
    number("intervalLeadingPrecision",type.intervalLeadingPrecision);
  }
  number("precision",type.precision);number("scale",type.scale);number("bits",type.bits);number("length",type.length);
  auto boolean=[&](const char *key,const auto &value) {out<<",\""<<key<<"\":";if(value)out<<(*value?"true":"false");else out<<"null";};
  boolean("unsigned",type.unsignedInteger);boolean("nationalCharacter",type.nationalCharacter);
  out<<",\"characterSet\":";strings(out,type.characterSet);out<<",\"collation\":";strings(out,type.collation);
  out<<",\"opaqueName\":";strings(out,type.opaqueName);out<<",\"opaqueArguments\":";strings(out,type.opaqueArguments);
  out<<",\"opaqueModifiers\":";strings(out,type.opaqueModifiers);out<<",\"flavor\":"<<json(type.flavor);
  if (type.structured) {
    out << ",\"structured\":{\"kind\":" << json(structuredTypeKindName(type.structured->kind))
        << ",\"names\":";
    strings(out, type.structured->names);
    out << ",\"fields\":[";
    for (std::size_t i = 0; i < type.structured->fields.size(); ++i) {
      if (i) out << ',';
      sqlTypeJson(out, type.structured->fields[i]);
    }
    out << "]}";
  }
  out << '}';
}

inline void namePartJson(std::ostream &out, const Compilation &c, const NamePart &part) {
  out << "{\"text\":" << json(model_detail::syntaxIdent(c, part.identifier))
      << ",\"quoted\":" << (part.quoted ? "true" : "false") << '}';
}

inline void names(std::ostream &out, const Compilation &c, const QualifiedName &name) {
  out << '[';
  bool comma = false;
  for (const auto &p : name) {
    if (comma)
      out << ',';
    comma = true;
    namePartJson(out, c, p);
  }
  out << ']';
}

inline void alias(std::ostream &out, const Compilation &c,
           const std::optional<NamePart> &p) {
  if (!p)
    out << "null";
  else
    names(out, c, {*p});
}


void windowSpecJson(std::ostream &out, const WindowSpec &spec);
void withinGroupJson(std::ostream &out,const std::shared_ptr<const WindowOrdering> &order);
void postgresJsonPredicateJson(std::ostream &out, const std::optional<PostgresJsonPredicate> &predicate);
void sqlServerTriggerTestJson(std::ostream &out, const SqlServerTriggerTest *test);
void sqlServerFullTextJson(std::ostream &out, const SqlServerFullTextPredicate *predicate);
void mySqlFullTextJson(std::ostream &out, std::optional<MySqlFullTextMode> mode);
void aggregateInputOrderJson(std::ostream &out,
                                const std::shared_ptr<const AggregateInputOrder> &aggregate);
void oracleListAggJson(std::ostream &out, const std::shared_ptr<const OracleListAgg> &list);
void groupConcatJson(std::ostream &out, const std::shared_ptr<const MySqlGroupConcat> &aggregate);
void mySqlJsonValueJson(std::ostream &out, const std::shared_ptr<const MySqlJsonValueSpec> &syntax);
void sqlServerJsonClauseJson(std::ostream &out, const std::shared_ptr<const SqlServerJsonClause> &constraint);
void intervalJson(std::ostream &out,const std::shared_ptr<const IntervalSpec> &spec);
const char *kind(ExprKind k, std::string_view value);
void olapNamespaceJson(std::ostream &out, const OlapNamespace &command);
void clickHouseMergeJson(std::ostream &out, const std::optional<ClickHouseMergeSource> &merge);
const char *clickHouseSettingKind(ClickHouseSettings::Kind kind);
void clickHouseChildrenJson(std::ostream &out, const std::vector<ClickHouseSettings::Value> &values);
void clickHouseSettingsJson(std::ostream &out, const std::shared_ptr<const ClickHouseSettings> &settings);
void clickHouseSubstitutionJson(std::ostream &out, const std::shared_ptr<const ClickHouseSubstitution> &parameter);
void clickHouseOutputJson(std::ostream &out, const std::shared_ptr<const ClickHouseOutput> &output);
void clickHouseJoinJson(std::ostream &out, const std::optional<ClickHouseJoinModifiers> &join);
void firebirdTrapsJson(std::ostream &out, FirebirdDecFloatTraps traps);
void firebirdLiteralCharsetJson(std::ostream &out, const std::shared_ptr<const FirebirdLiteralCharset> &charset);
void queryHintsJson(std::ostream &out, const std::vector<SqlServerQueryHint> &hints);
void teradataSampleJson(std::ostream &out, const std::shared_ptr<const TeradataSample> &sample);
void exasolSkylineJson(std::ostream &out, const std::shared_ptr<const ExasolSkyline> &skyline);
void oracleRowSourceJson(std::ostream &out, const OracleRowSource &row);
void trinoUnnestJson(std::ostream &out, const TrinoUnnest &unnest);
void firebirdProcedureSourceJson(std::ostream &out, const FirebirdProcedureSource &procedure);
void spannerChangeReadJson(std::ostream &out, const std::shared_ptr<const SpannerChangeRead> &read);
void tiDbSnapshotJson(std::ostream &out, const std::optional<TiDbSnapshot> &snapshot);
void hsqlDbHistoryJson(std::ostream &out, const std::shared_ptr<const HsqlDbHistoricalRead> &history);
void snowflakeFlattenJson(std::ostream &out, const SnowflakeFlattenSyntax &flatten);
void sqlServerStatisticsOptionsJson(std::ostream &out, const std::vector<SqlServerStatisticsOption> &options);
void mySqlAccountJson(std::ostream &out, const RoleAccount &account);
void mySqlAccountsJson(std::ostream &out, const std::vector<RoleAccount> &accounts);
void mySqlAccountManagementJson(std::ostream &out, const std::shared_ptr<const MySqlAccountManagement> &command);
void mySqlReplicationJson(std::ostream &out, const std::shared_ptr<const MySqlReplication> &command);
void couchbaseUpdateJson(std::ostream &out, const std::vector<CouchbaseUpdateTerm> &terms);
void vitessTargetJson(std::ostream &out, const VitessRoutingTarget &target, const char *field = "vitessTarget");
void vitessSequenceJson(std::ostream &out, const VitessSequenceRead &read);
void vitessExplainJson(std::ostream &out, const VitessExplain &explain, QueryId source);
void couchbaseInsertJson(std::ostream &out, const CouchbaseInsert &insert);
void couchbaseProjectionJson(std::ostream &out, std::optional<CouchbaseProjectionMode> projection,
                             const char *field = "couchbaseProjection");
void sqlServerSetJson(std::ostream &out, const std::shared_ptr<const SqlServerSet> &setting);
void oracleSettingsJson(std::ostream &out, const std::vector<OracleSessionSetting> &settings);
void oracleSessionJson(std::ostream &out, const std::shared_ptr<const std::vector<OracleSessionSetting>> &settings);
void postgresSearchPathJson(std::ostream &out, const PgSearchPath *setting);
void postgresWalWaitJson(std::ostream &out, const std::shared_ptr<const PgWalWait> &wait);
void postgresRuntimeSettingJson(std::ostream &out, const PgRuntimeSetting *setting);
void informixDatabaseSessionJson(std::ostream &out, const std::shared_ptr<const InformixDatabaseSession> &session);
void mysqlSignalJson(std::ostream &out, const std::shared_ptr<const MySqlSignalSpec> &signal,
                     const std::vector<ExprId> &values);
void mySqlFileFormatJson(std::ostream &out, const MySqlFileFormat &format);
void mySqlFileOutputJson(std::ostream &out, const std::shared_ptr<const MySqlFileOutput> &output);
void mySqlSelectIntoJson(std::ostream &out, const std::shared_ptr<const MySqlSelectInto> &into);
void mySqlLoadDataJson(std::ostream &out, const std::shared_ptr<const MySqlLoadData> &load);
void mysqlSetVariablesJson(std::ostream &out, const std::shared_ptr<const std::vector<MySqlSetTarget>> &targets,
                           const std::vector<ExprId> &values);
void db2PathJson(std::ostream &out, const std::shared_ptr<const Db2PathSetting> &setting);
void db2zStorageJson(std::ostream &out, const std::shared_ptr<const Db2zStorageCommand> &command);
void db2SchemaJson(std::ostream &out, const std::shared_ptr<const Db2SchemaSetting> &setting);
void order(std::ostream &out, const std::vector<OrderItem> &items);
void googleSqlValueTableBegin(std::ostream &out, const GoogleSqlValueTableSyntax &syntax);
void sparkPartitioning(std::ostream &out, const std::shared_ptr<const SparkPartitioning> &partition);
void interpolationJson(std::ostream &out, const std::shared_ptr<const ClickHouseInterpolation> &value);
void assignments(std::ostream &out, const std::vector<Assignment> &values);
void rows(std::ostream &out, const std::vector<std::vector<ExprId>> &values);
void ksqlDurationJson(std::ostream &out, const char *field, const KsqlDuration &value);
void ksqlJoinJson(std::ostream &out, const std::shared_ptr<const KsqlJoinWindow> &window);
void sqlServerAssignmentJson(std::ostream &out, const SqlServerScalarAssignment &assignment, ExprId value);
void tiDbAdvisorJson(std::ostream &out, const std::shared_ptr<const TiDbIndexAdvisor> &advisor);
void fabricWarehouseSnapshotJson(std::ostream &out, const std::shared_ptr<const FabricWarehouseSnapshot> &snapshot);
void explainJson(std::ostream &out, const std::shared_ptr<const PostgresExplain> &explain, QueryId query);
void pinotOptionsJson(std::ostream &out, std::string_view name,
                      const PinotQueryOptions *options);
void dumpDialectAstStatements(std::ostream &out, const Compilation &c, const Statement &s);
void dumpDialectAstStatements(std::ostream &out, const Compilation &c, const ModelStatement &m);

inline const Compilation &resolveDumpCompilation(const Compilation &c,
                                                 std::unique_ptr<Compilation> &temp) {
  if (tryParseArena(c)) return c;
  temp = std::make_unique<Compilation>(c.dialect, c.source.text(), c.options, c.source.name());
  temp->names = c.names;
  try {
    lex(*temp);
    if (temp->diagnostics.empty()) createParser(*temp)->parse();
    ensureParseArena(*temp);
  } catch (const CompilationAborted &) {
    ensureParseArena(*temp);
  }
  return *temp;
}

} // namespace quesail::sql::compiler::dump_detail
