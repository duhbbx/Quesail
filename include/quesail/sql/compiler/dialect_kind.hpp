// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "source.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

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
std::optional<SqlExtension> h2ModeExtension(std::string_view name);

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
enum class OpenGaussMode { Oracle, MySql, Teradata, PostgreSql, GaussMySql };
inline bool isMySqlOpenGaussMode(OpenGaussMode mode) {
  return mode == OpenGaussMode::MySql || mode == OpenGaussMode::GaussMySql;
}
std::optional<OpenGaussMode> parseOpenGaussMode(std::string_view name);
std::string_view openGaussModeName(OpenGaussMode mode);
enum class BabelfishRowversionMode { Strict, Ignore, Unknown };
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
constexpr bool jsonMembershipDialect(Dialect dialect) {
  return dialect == Dialect::MySQL || dialect == Dialect::TiDB;
}

} // namespace quesail::sql::compiler
