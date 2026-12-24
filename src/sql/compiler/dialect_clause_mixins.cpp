// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/clause_mixins.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler {
namespace {

constexpr std::uint32_t bit(ClauseMixinBit b) noexcept {
  return static_cast<std::uint32_t>(b);
}

} // namespace

ClauseMixinSpec clauseMixinSpecFor(DialectProfile profile,
                                   const LanguageOptions *options) noexcept {
  ClauseMixinSpec spec;
  const auto &dspec = dialectSpecFor(profile);
  const auto &ptraits = dialectParserTraits(profile.dialect);
  const auto &ltraits = lexerDialectTraits(profile);
  const auto syn = syntaxDialectTraits(profile);

  // 1. QUALIFY
  spec.policy.qualifyBeforeWindow = ptraits.hasGoogleSqlParserRules;
  spec.policy.qualifyStarRocksFilter = (profile.extension == SqlExtension::StarRocks);
  if (hasFeatureGrammar(profile, SqlFeature::Qualify)) {
    spec.enabledMask |= bit(ClauseMixinBit::Qualify);
  }

  // 2. PREWHERE
  if (profile.extension == SqlExtension::ClickHouse) {
    spec.enabledMask |= bit(ClauseMixinBit::Prewhere);
  }

  // 3. CONNECT BY
  if (dspec.isFamily(DialectFamily::Oracle) ||
      ptraits.supportsConnectBy ||
      profile.extension == SqlExtension::Dameng ||
      profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::MariaDbOracle ||
      profile.extension == SqlExtension::OceanBaseOracle ||
      profile.dialect == Dialect::Snowflake ||
      profile.dialect == Dialect::Exasol ||
      ptraits.hasSnowflakeParserRules ||
      ptraits.hasCubridParserRules) {
    spec.enabledMask |= bit(ClauseMixinBit::ConnectBy);
  }

  // 4. JSON_TABLE
  if (syn.isPostgres && usesCoreSqlGrammar(profile.extension)) {
    spec.enabledMask |= bit(ClauseMixinBit::JsonTable);
    spec.policy.jsonTablePostgresForm = true;
  } else if (syn.isMySql || syn.isMariaDb || syn.isOracle) {
    spec.enabledMask |= bit(ClauseMixinBit::JsonTable);
    spec.policy.jsonTableSelectOnly = true;
  }

  // 5. PIVOT / UNPIVOT
  const bool calcitePivotExt =
      profile.extension == SqlExtension::BigQuery ||
      profile.extension == SqlExtension::StarRocks ||
      profile.extension == SqlExtension::Redshift ||
      profile.extension == SqlExtension::DatabricksSql ||
      ptraits.hasSnowflakeParserRules;
  const bool calciteAhead = (syn.isPostgres && options && options->calciteExtensions) || calcitePivotExt;
  if (syn.isOracle || syn.isSqlServer || calciteAhead) {
    spec.enabledMask |= bit(ClauseMixinBit::Pivot);
    spec.policy.pivotOracleStyle = syn.isOracle;
    spec.policy.pivotCalciteStyle = calciteAhead;
    spec.policy.pivotSqlServerStyle = syn.isSqlServer;
    spec.policy.pivotMultiAggregate =
        syn.isOracle || profile.extension == SqlExtension::StarRocks ||
        ptraits.hasSnowflakeParserRules || profile.extension == SqlExtension::BigQuery;
    spec.policy.pivotRequireOutputAlias =
        !syn.isOracle && profile.extension != SqlExtension::BigQuery &&
        profile.extension != SqlExtension::StarRocks &&
        profile.extension != SqlExtension::Redshift;
    spec.policy.unpivotRequireOutputAlias =
        !syn.isOracle && profile.extension != SqlExtension::BigQuery &&
        profile.extension != SqlExtension::StarRocks &&
        profile.extension != SqlExtension::DatabricksSql &&
        !ptraits.hasSnowflakeParserRules;
  } else if (profile.extension == SqlExtension::DuckDb) {
    spec.enabledMask |= bit(ClauseMixinBit::Pivot);
  }

  // 6. Window EXCLUDE (exact parity with syntaxDialectTraits.supportsWindowExclude)
  if (syn.supportsWindowExclude) {
    spec.enabledMask |= bit(ClauseMixinBit::WindowExclude);
  }

  // 7. RETURNING / OUTPUT
  if (dspec.isFamily(DialectFamily::Postgres)) {
    spec.enabledMask |= bit(ClauseMixinBit::Returning);
    spec.policy.returningNothing = (profile.extension == SqlExtension::CockroachDb);
  } else if (dspec.isFamily(DialectFamily::Sqlite) ||
             dspec.isFamily(DialectFamily::Firebird) ||
             profile.dialect == Dialect::MariaDB) {
    spec.enabledMask |= bit(ClauseMixinBit::Returning);
  } else if (dspec.isFamily(DialectFamily::Oracle)) {
    spec.enabledMask |= bit(ClauseMixinBit::Returning);
    spec.policy.returningInto = true;
  } else if (dspec.isFamily(DialectFamily::SqlServer)) {
    spec.enabledMask |= bit(ClauseMixinBit::Returning);
    spec.policy.outputClause = true;
  }

  // 8. MERGE INTO (exact parity with merge.cpp baseline)
  if (syn.isPostgres || syn.isOracle || syn.isSqlServer || syn.isH2 || syn.isDb2 ||
      profile.dialect == Dialect::Derby || ltraits.isSparkSql ||
      ptraits.hasSnowflakeParserRules || ptraits.hasGoogleSqlParserRules ||
      ptraits.hasTrinoParserRules || syn.isFirebird) {
    spec.enabledMask |= bit(ClauseMixinBit::Merge);
    spec.policy.mergeWhenNotMatchedBySource =
        dspec.isFamily(DialectFamily::SqlServer) ||
        dspec.isFamily(DialectFamily::Postgres) ||
        profile.extension == SqlExtension::BigQuery ||
        profile.extension == SqlExtension::DuckDb;
    spec.policy.mergeReturningClause =
        dspec.isFamily(DialectFamily::Postgres) ||
        dspec.isFamily(DialectFamily::SqlServer);
  }

  return spec;
}

} // namespace quesail::sql::compiler
