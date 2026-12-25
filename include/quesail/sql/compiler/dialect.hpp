// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "source.hpp"
#include "types.hpp"
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class Dialect {
  MySQL,
  PostgreSQL,
  Oracle,
  SQLite,
  SQLServer,
  MariaDB,
  OceanBase,
  TiDB,
  H2,
  Db2,
  Firebird,
  Trino,
  SparkSql,
  GoogleSql,
  Snowflake,
  Impala,
  Dremio,
  Databend,
  Kylin,
  SapHana,
  Phoenix,
  Informix,
  Vertica,
  Teradata,
  Exasol,
  QuestDb,
  InfluxDb3,
  CnosDb,
  Tdengine,
  IoTDbTable,
  Ignite2,
  Ignite3,
  Access,
  Iris,
  Cache,
  HsqlDb,
  Derby,
  IoTDbTree,
  Flink,
  Cassandra,
  MonetDb,
  Ydb,
  Drill,
  Druid,
  Pinot,
  Cubrid,
  SqlAnywhere,
  KsqlDb,
  Netezza,
  VoltDb,
  CouchbaseSql,
  Count
};
constexpr bool isEmbeddedJavaSql(Dialect dialect) { return dialect == Dialect::HsqlDb || dialect == Dialect::Derby; }
constexpr bool isInterSystemsSql(Dialect dialect) { return dialect == Dialect::Iris || dialect == Dialect::Cache; }
constexpr bool isIgniteSql(Dialect dialect) { return dialect == Dialect::Ignite2 || dialect == Dialect::Ignite3; }
constexpr bool isMySqlDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::MariaDB ||
         dialect == Dialect::OceanBase || dialect == Dialect::TiDB;
}
constexpr bool isWarehouseSql(Dialect dialect) {
  return dialect == Dialect::SparkSql || dialect == Dialect::GoogleSql || dialect == Dialect::Flink;
}
constexpr bool isLakehouseSql(Dialect dialect) {
  return dialect == Dialect::Impala || dialect == Dialect::Dremio || dialect == Dialect::Databend;
}
const char *dialectName(Dialect dialect);
std::optional<Dialect> parseDialect(std::string_view name);
// Source identifier folding; does not assume a database collation policy.
std::string canonicalIdentifier(Dialect, std::string value, bool quoted);
bool allowsDerivedColumnAliases(Dialect);


enum class SqlExtension {
  None, DuckDb, ClickHouse, CockroachDb, Doris, StarRocks, YugabyteDb, OceanBaseOracle,
  OpenGauss, Dameng, PrestoSql, PolarDbPostgres, Dolt, GreatSql, PolarDbMySql,
  TimescaleDb, SelectDb, Turso, CloudflareD1, Rqlite, Hive, DatabricksSql,
  BigQuery, Spanner, SpannerPostgres, Redshift, Cloudberry, RisingWave, Materialize, YashanDb, KwDb, TdSql, OpenTenBase, PolarDbX, GBase8a, GBase8s, GBase8c, XuguDb, GoldenDb, ManticoreSearch, Inceptor, ArgoDb, Doltgres, IvorySql, SunDb, Oscar, Vastbase, HighGo, HighGoMySql, ScyllaDb, SingleStore, Hologres, CrateDb, SynapseDedicated, Firebolt, Greenplum, FireboltCore, AlloyDb, TimesTen, TimesTenScaleout, Athena, SapAse, Yellowbrick, Babelfish, SapIq, AuroraDsql, Vitess, Db2ForI, Db2ForISystem, Db2ForZos, MariaDbOracle, FabricWarehouse, EdbAdvancedServer, MySqlNdb, H2Oracle, H2Strict, H2Postgres, H2MySql, H2MariaDb, H2MsSqlServer, H2LegacyMode, H2Db2, H2Derby, H2HsqlDb, Count
};
constexpr bool isGreenplumFamily(SqlExtension extension) {
  return extension == SqlExtension::Greenplum || extension == SqlExtension::Cloudberry;
}
constexpr bool isTimesTenFamily(SqlExtension extension) {
  return extension == SqlExtension::TimesTen || extension == SqlExtension::TimesTenScaleout;
}
constexpr bool isFireboltFamily(SqlExtension extension) {
  return extension == SqlExtension::Firebolt || extension == SqlExtension::FireboltCore;
}
constexpr bool isDb2ForI(SqlExtension extension) {
  return extension == SqlExtension::Db2ForI || extension == SqlExtension::Db2ForISystem;
}
constexpr bool h2MySqlFamilyMode(SqlExtension extension) {
  return extension == SqlExtension::H2MySql || extension == SqlExtension::H2MariaDb;
}
enum class H2ModeFeature : std::uint32_t {
  SelectTop = 1u << 0, ModifyTop = 1u << 1, Limit = 1u << 2, Minus = 1u << 3,
  EmptyIn = 1u << 4, AutoIncrement = 1u << 5, IdentityType = 1u << 6, SerialTypes = 1u << 7,
  IdentityClause = 1u << 8, SequencePseudoColumn = 1u << 9, MergeWhere = 1u << 10,
  BitData = 1u << 11, IsolationSuffix = 1u << 12, DummyTable = 1u << 13,
  TextPlus = 1u << 14, IgnoreNullExtremes = 1u << 15, LegacyTimestampTypes = 1u << 16
};
bool supportsH2ModeFeature(SqlExtension extension, H2ModeFeature feature);

constexpr bool usesCoreSqlGrammar(SqlExtension extension) {
  switch (extension) {
  case SqlExtension::None:
  case SqlExtension::PolarDbPostgres:
  case SqlExtension::AuroraDsql:
  case SqlExtension::EdbAdvancedServer:
  case SqlExtension::GreatSql:
  case SqlExtension::MySqlNdb:
  case SqlExtension::Vitess:
  case SqlExtension::PolarDbMySql:
  case SqlExtension::TimescaleDb:
  case SqlExtension::Turso:
  case SqlExtension::CloudflareD1:
  case SqlExtension::Rqlite:
  case SqlExtension::Cloudberry: case SqlExtension::Greenplum:
  case SqlExtension::KwDb:
  case SqlExtension::TdSql:
  case SqlExtension::OpenTenBase:
  case SqlExtension::PolarDbX:
  case SqlExtension::GBase8a:
  case SqlExtension::GBase8c:
  case SqlExtension::GoldenDb:
  case SqlExtension::Doltgres:
  case SqlExtension::IvorySql:
  case SqlExtension::Vastbase:
  case SqlExtension::HighGo:
  case SqlExtension::SingleStore: case SqlExtension::Hologres: case SqlExtension::AlloyDb: return true;
  default: return false;
  }
}
struct DialectProfile {
  Dialect dialect;
  SqlExtension extension = SqlExtension::None;
  bool operator==(const DialectProfile &other) const {
    return dialect == other.dialect && extension == other.extension;
  }
  bool operator!=(const DialectProfile &other) const { return !(*this == other); }
};
constexpr bool isMppSql(Dialect dialect) {
  return dialect == Dialect::Vertica || dialect == Dialect::Teradata || dialect == Dialect::Exasol || dialect == Dialect::Netezza;
}
constexpr bool caseInsensitiveIdentifiers(Dialect dialect) {
  return dialect == Dialect::Vertica || dialect == Dialect::Teradata || dialect == Dialect::QuestDb ||
         dialect == Dialect::Tdengine || dialect == Dialect::IoTDbTable ||
         dialect == Dialect::Access || dialect == Dialect::Cubrid || dialect == Dialect::SqlAnywhere || dialect == Dialect::VoltDb ||
         isInterSystemsSql(dialect);
}
constexpr bool isDataFusionSql(Dialect dialect) {
  return dialect == Dialect::CnosDb || dialect == Dialect::InfluxDb3;
}
constexpr bool analysisOnlyProfile(DialectProfile profile) {
  return isWarehouseSql(profile.dialect) || isLakehouseSql(profile.dialect) || profile.dialect == Dialect::Snowflake ||
         profile.dialect == Dialect::Kylin || profile.dialect == Dialect::SapHana || profile.dialect == Dialect::Phoenix ||
         profile.dialect == Dialect::Informix || isMppSql(profile.dialect) ||
         profile.dialect == Dialect::QuestDb || isDataFusionSql(profile.dialect) ||
         profile.dialect == Dialect::Tdengine || profile.dialect == Dialect::IoTDbTable ||
         profile.dialect == Dialect::IoTDbTree || isIgniteSql(profile.dialect) ||
         profile.extension == SqlExtension::Redshift || profile.extension == SqlExtension::SpannerPostgres ||
         profile.dialect == Dialect::Access || isInterSystemsSql(profile.dialect) || isEmbeddedJavaSql(profile.dialect) ||
         isGreenplumFamily(profile.extension) || profile.extension == SqlExtension::RisingWave ||
         profile.extension == SqlExtension::Materialize || profile.extension == SqlExtension::YashanDb ||
         profile.extension == SqlExtension::KwDb || profile.extension == SqlExtension::TdSql ||
         profile.extension == SqlExtension::OpenTenBase || profile.extension == SqlExtension::PolarDbX ||
         profile.extension == SqlExtension::GBase8a || profile.extension == SqlExtension::GBase8c ||
         profile.extension == SqlExtension::XuguDb || profile.extension == SqlExtension::GoldenDb ||
         profile.extension == SqlExtension::ManticoreSearch ||
         profile.extension == SqlExtension::Doltgres || profile.extension == SqlExtension::IvorySql ||
         profile.extension == SqlExtension::SunDb || profile.extension == SqlExtension::Oscar ||
         profile.extension == SqlExtension::Vastbase || profile.extension == SqlExtension::HighGo ||
         profile.extension == SqlExtension::HighGoMySql || profile.extension == SqlExtension::SingleStore ||
         profile.extension == SqlExtension::Hologres || profile.extension == SqlExtension::CrateDb ||
         profile.dialect == Dialect::Cassandra || profile.dialect == Dialect::MonetDb ||
         profile.dialect == Dialect::Ydb || profile.dialect == Dialect::Drill || profile.dialect == Dialect::Druid ||
         profile.dialect == Dialect::Pinot || profile.dialect == Dialect::Cubrid || profile.dialect == Dialect::SqlAnywhere || profile.dialect == Dialect::KsqlDb || profile.dialect == Dialect::VoltDb ||
         profile.extension == SqlExtension::SynapseDedicated || profile.extension == SqlExtension::AlloyDb ||
         profile.extension == SqlExtension::SapAse || profile.extension == SqlExtension::Yellowbrick ||
         profile.extension == SqlExtension::Babelfish || profile.extension == SqlExtension::AuroraDsql ||
         profile.extension == SqlExtension::Vitess || isDb2ForI(profile.extension) ||
         profile.extension == SqlExtension::Db2ForZos ||
         profile.extension == SqlExtension::MariaDbOracle || profile.extension == SqlExtension::FabricWarehouse ||
         profile.extension == SqlExtension::EdbAdvancedServer || profile.extension == SqlExtension::MySqlNdb ||
         (profile.dialect == Dialect::H2 && profile.extension != SqlExtension::None) ||
         profile.dialect == Dialect::CouchbaseSql ||
         isFireboltFamily(profile.extension) || isTimesTenFamily(profile.extension);
}
std::optional<DialectProfile> parseDialectProfile(std::string_view name);
std::string_view dialectProfileName(DialectProfile profile);
enum class OpenGaussMode { Oracle, MySql, Teradata, PostgreSql };
std::optional<OpenGaussMode> parseOpenGaussMode(std::string_view name);
std::string_view openGaussModeName(OpenGaussMode mode);
constexpr bool supportsQualify(SqlExtension extension) {
  return extension == SqlExtension::DuckDb || extension == SqlExtension::ClickHouse ||
         extension == SqlExtension::StarRocks || extension == SqlExtension::DatabricksSql ||
         extension == SqlExtension::BigQuery || extension == SqlExtension::Redshift ||
         extension == SqlExtension::FabricWarehouse;
}
constexpr bool supportsQualify(Dialect dialect, SqlExtension extension) {
  return dialect == Dialect::H2 || dialect == Dialect::Snowflake || dialect == Dialect::Dremio ||
         dialect == Dialect::Databend || dialect == Dialect::Teradata || dialect == Dialect::Pinot ||
         supportsQualify(extension);
}
constexpr bool isDorisGrammar(SqlExtension extension) {
  return extension == SqlExtension::Doris || extension == SqlExtension::SelectDb;
}
constexpr bool isOlapExtension(SqlExtension extension) {
  return isDorisGrammar(extension) || extension == SqlExtension::StarRocks;
}
struct MySqlVersion {
  int major = 0;
  int minor = 0;
  std::optional<int> patch;
  bool operator==(const MySqlVersion &other) const {
    return major == other.major && minor == other.minor && patch == other.patch;
  }
  bool operator!=(const MySqlVersion &other) const { return !(*this == other); }
};
std::optional<MySqlVersion> parseMySqlVersion(std::string_view version);
struct EngineVersion {
  int major = 0;
  std::optional<int> minor, patch, revision;
  bool operator==(const EngineVersion &) const;
  // A version family can omit the components it does not identify.
  bool couldMeet(int major, int minor = 0, int patch = 0, int revision = 0) const;
};
std::optional<EngineVersion> parseEngineVersion(std::string_view version);
enum class Db2DecimalMode { Default, Dec15, Dec31 };
struct Db2AggregateOptions {
  std::optional<bool> largeAggregation;
  std::optional<Db2DecimalMode> decimalMode;
  bool operator==(const Db2AggregateOptions &other) const {
    return largeAggregation == other.largeAggregation && decimalMode == other.decimalMode;
  }
};
struct ServerVersionOptions {
  bool mysqlLegacyLockPriority = false; // MySQL removed LOW_PRIORITY WRITE table locks in 8.4.
  bool iotdbTable = false;
  std::optional<DialectProfile> queryEngine;
  std::optional<int> postgresMajor, oracleMajor, oracleReleaseUpdate, sqlServerMajor;
  std::optional<int> sqlServerCompatibilityLevel;
  std::optional<bool> synapseMultiColumnDistribution;
  std::optional<bool> sqlServerCaseSensitiveIdentifiers;
  std::optional<std::pair<int, int>> mariaDbVersion;
  std::optional<MySqlVersion> mySqlVersion;
  Db2AggregateOptions db2Aggregates;
  std::optional<EngineVersion> tiDbVersion, oceanBaseVersion;
  std::optional<EngineVersion> openGaussVersion;
  // Native product releases for compatibility profiles, independent of wire versions.
  std::optional<EngineVersion> nativeProductVersion;
  std::optional<OpenGaussMode> openGaussMode;
  bool postgresPackages = false;
  // GaussDB shares PostgreSQL's core parser, not its procedure body syntax.
  bool gaussProcedures = false;
  bool operator==(const ServerVersionOptions &other) const {
    return postgresMajor == other.postgresMajor && oracleMajor == other.oracleMajor &&
        oracleReleaseUpdate == other.oracleReleaseUpdate && sqlServerMajor == other.sqlServerMajor &&
        sqlServerCompatibilityLevel == other.sqlServerCompatibilityLevel &&
        synapseMultiColumnDistribution == other.synapseMultiColumnDistribution &&
        sqlServerCaseSensitiveIdentifiers == other.sqlServerCaseSensitiveIdentifiers &&
        mySqlVersion == other.mySqlVersion && mariaDbVersion == other.mariaDbVersion &&
        db2Aggregates == other.db2Aggregates &&
        tiDbVersion == other.tiDbVersion && oceanBaseVersion == other.oceanBaseVersion &&
        openGaussVersion == other.openGaussVersion && openGaussMode == other.openGaussMode &&
        nativeProductVersion == other.nativeProductVersion &&
        mysqlLegacyLockPriority == other.mysqlLegacyLockPriority && iotdbTable == other.iotdbTable &&
        queryEngine == other.queryEngine && postgresPackages == other.postgresPackages &&
        gaussProcedures == other.gaussProcedures;
  }
  bool operator!=(const ServerVersionOptions &other) const { return !(*this == other); }
};
enum class DrillIdentifierQuote { Backtick, DoubleQuote, Bracket };
struct DrillQuotingChange {
  bool system = false;
  std::optional<DrillIdentifierQuote> value; // No value represents RESET.
  SourceRange origin;
};
struct DrillQuotingState {
  std::optional<DrillIdentifierQuote> system, session;
  DrillIdentifierQuote effective(DrillIdentifierQuote initial) const {
    return session.value_or(system.value_or(initial));
  }
  void apply(const DrillQuotingChange &change) {
    if (change.system) system = change.value.value_or(DrillIdentifierQuote::Backtick);
    else session = change.value;
  }
};
enum class SqlServerResultAnalysis { None, Batch, EmbeddedBatches };
enum class BabelfishRowversionMode { Strict, Ignore, Unknown };
struct LanguageOptions : ServerVersionOptions {
  SqlExtension extension = SqlExtension::None;
  Limits limits;
  bool mysqlAnsiQuotes = false;
  bool mysqlNoBackslashEscapes = false;
  bool mysqlPipesAsConcat = false;
  std::function<bool()> shouldStop;
  // Session values, when available. Missing facts must not be replaced by
  // server defaults, since either option can be overridden on a connection.
  std::optional<int> mysqlDivisionPrecisionIncrement;
  // MariaDB may ignore explicit values for generated columns in non-strict sessions.
  std::optional<bool> mariaDbStrictMode;
  std::optional<bool> mysqlNoUnsignedSubtraction;
  std::optional<bool> duckDbIntegerDivision; // Effective integer_division setting, when known.
  bool calciteExtensions = false;
  // Opt-in direct lossless CST -> ModelProgram path bypassing Parser/ASTContext for core SQL.
  // Keep false by default for compile() because compile() also serves as the strict 50-dialect
  // syntax/version/conformance oracle; SqlQueryGraph (IDE + LSP) and graduated dialects default to direct CST.
  bool cstDirectModelLowering = false;
  // Explicitly force the legacy Parser path even for dialects graduated to strict CST default.
  bool forceLegacyParser = false;
  bool describeSelectArity = false, describeQueryOutput = false;
  SqlServerResultAnalysis sqlServerResultAnalysis = SqlServerResultAnalysis::None;
  bool checkEmbeddedSql = false; // Runtime advisory on directly quoted SQL text.
  // MySQL/MariaDB/TiDB native function-token lookup skips whitespace in this mode.
  bool mysqlIgnoreSpace = false;
  bool sqlServerQuotedIdentifier = true;
  std::optional<bool> sapAseQuotedIdentifier;
  BabelfishRowversionMode babelfishRowversion = BabelfishRowversionMode::Strict;
  bool tsqlQuotedIdentifier() const {
    return extension == SqlExtension::SapAse ? sapAseQuotedIdentifier.value_or(false) : sqlServerQuotedIdentifier;
  }
  bool ydbAnsiLexer = false;
  bool cubridAnsiQuotes = true;
  bool cubridBackslashEscapes = false;
  bool sqlAnywhereQuotedIdentifier = true;
  bool sqlAnywhereLimitKeyword = false;
  bool sqlAnywhereLimitNonKeyword = false;
  DrillIdentifierQuote drillIdentifierQuote = DrillIdentifierQuote::Backtick;
  DrillQuotingState drillQuotingState;
  // Effective SQL Server ANSI_NULLS mode, when known by the caller or script.
  std::optional<bool> sqlServerAnsiNulls;
  bool supportsGaussProcedures(Dialect dialect) const {
    return dialect == Dialect::PostgreSQL &&
           (extension == SqlExtension::OpenGauss || (extension == SqlExtension::None && gaussProcedures));
  }
  void setServerVersions(const ServerVersionOptions &versions) { ServerVersionOptions::operator=(versions); }
  // SQLite's native major*1000000 + minor*1000 + patch version encoding.
  std::optional<int> sqliteVersionNumber = {};
  // Library builds can omit JSON modules, even when the release number qualifies.
  std::optional<bool> sqliteTextJsonWalk, sqliteBinaryJsonWalk;
  bool mySqlAtLeast(int major, int minor, int patch = 0) const {
    if (!mySqlVersion) return true;
    if (mySqlVersion->major != major) return mySqlVersion->major > major;
    if (mySqlVersion->minor != minor) return mySqlVersion->minor > minor;
    return !mySqlVersion->patch || *mySqlVersion->patch >= patch;
  }
  bool mysqlAnsiIdentifiers() const {
    return mysqlAnsiQuotes || extension == SqlExtension::MariaDbOracle || extension == SqlExtension::ClickHouse;
  }
  bool mariaDbAtLeast(int major, int minor = 0) const {
    if (!mariaDbVersion && extension == SqlExtension::MariaDbOracle && nativeProductVersion)
      return nativeProductVersion->couldMeet(major, minor);
    return mariaDbVersion.value_or(std::pair<int, int>{11, 4}) >= std::pair<int, int>{major, minor};
  }
  bool sqlServerAtLeast(int version) const { return !sqlServerMajor || *sqlServerMajor >= version; }
  bool oracleAtLeast(int version) const { return !oracleMajor || *oracleMajor >= version; }
  bool postgresAtLeast(int version) const { return !postgresMajor || *postgresMajor >= version; }

  // Optional editor analysis. Execution, conversion and completion do not
  // need to collect projection reads and leave this at zero.
  std::size_t unreferencedOutputLimit = 0;
  // Optional byte offset for expected-token probe collection in the parser.
  std::optional<std::size_t> expectedTokensCursor = std::nullopt;
};
constexpr bool jsonMembershipDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::TiDB;
}

} // namespace quesail::sql::compiler
