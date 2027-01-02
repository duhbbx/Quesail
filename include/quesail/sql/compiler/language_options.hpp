// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_kind.hpp"
#include "types.hpp"
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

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
enum class SqlServerResultAnalysis { None, Batch, EmbeddedBatches };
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
  bool describeSelectArity = false, describeQueryOutput = false;
  bool collectPhaseTrace = false;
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

} // namespace quesail::sql::compiler
