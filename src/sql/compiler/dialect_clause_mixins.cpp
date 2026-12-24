// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/clause_mixins.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

namespace quesail::sql::compiler {
namespace {

constexpr std::uint32_t bit(ClauseMixinBit b) noexcept {
  return static_cast<std::uint32_t>(b);
}

} // namespace

ClauseMixinSpec clauseMixinSpecFor(DialectProfile profile) noexcept {
  ClauseMixinSpec spec;
  const auto &dspec = dialectSpecFor(profile);
  const auto &ptraits = dialectParserTraits(profile.dialect);
  const auto &ltraits = lexerDialectTraits(profile);

  // 1. QUALIFY
  if (profile.dialect == Dialect::Snowflake ||
      profile.extension == SqlExtension::BigQuery ||
      profile.extension == SqlExtension::DuckDb ||
      profile.extension == SqlExtension::DatabricksSql ||
      profile.dialect == Dialect::Teradata ||
      profile.extension == SqlExtension::ClickHouse ||
      profile.dialect == Dialect::Exasol ||
      ptraits.hasSnowflakeParserRules ||
      ltraits.isGoogleSql) {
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
      profile.dialect == Dialect::Snowflake ||
      profile.extension == SqlExtension::OceanBaseOracle ||
      ptraits.hasCubridParserRules ||
      ptraits.hasSnowflakeParserRules) {
    spec.enabledMask |= bit(ClauseMixinBit::ConnectBy);
  }

  // 4. JSON_TABLE
  if (dspec.isFamily(DialectFamily::MySql) ||
      dspec.isFamily(DialectFamily::Oracle) ||
      dspec.isFamily(DialectFamily::Postgres) ||
      dspec.isFamily(DialectFamily::Db2)) {
    spec.enabledMask |= bit(ClauseMixinBit::JsonTable);
  }

  // 5. PIVOT / UNPIVOT
  if (dspec.isFamily(DialectFamily::Oracle) ||
      dspec.isFamily(DialectFamily::SqlServer) ||
      profile.dialect == Dialect::Snowflake ||
      profile.extension == SqlExtension::DuckDb ||
      profile.extension == SqlExtension::BigQuery ||
      ltraits.isSparkSql ||
      ptraits.hasSnowflakeParserRules) {
    spec.enabledMask |= bit(ClauseMixinBit::Pivot);
  }

  // 6. Window EXCLUDE
  if (dspec.isFamily(DialectFamily::Postgres) ||
      dspec.isFamily(DialectFamily::Sqlite) ||
      profile.extension == SqlExtension::DuckDb ||
      profile.dialect == Dialect::Trino ||
      profile.dialect == Dialect::Snowflake ||
      ptraits.hasSnowflakeParserRules) {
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

  // 8. MERGE INTO
  if (dspec.isFamily(DialectFamily::Oracle) ||
      dspec.isFamily(DialectFamily::Postgres) ||
      dspec.isFamily(DialectFamily::SqlServer) ||
      dspec.isFamily(DialectFamily::Db2) ||
      profile.dialect == Dialect::Snowflake ||
      profile.extension == SqlExtension::BigQuery ||
      profile.extension == SqlExtension::DuckDb ||
      ptraits.hasSnowflakeParserRules) {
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
