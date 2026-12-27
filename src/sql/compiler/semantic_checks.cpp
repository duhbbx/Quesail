// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/mysql_numeric.hpp"
#include "mysql_array_index.hpp"
#include "mysql_json_functions.hpp"
#include "mysql_generated.hpp"
#include "calendar_fields.hpp"
#include "doris_policy.hpp"
#include "doris_columns.hpp"
#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include "quesail/sql/compiler/oracle_null_functions.hpp"
#include "aggregate_functions.hpp"
#include "db2_order.hpp"
#include "db2i.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "tidb_index.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {

void runModelSemanticsPass(Compilation &c);
void runMySqlSpecialIndexChecks(Compilation &c);
void runMySqlFullTextSearchChecks(Compilation &c);

namespace {
void validateMySqlReadNesting(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  if (!dialectSemanticTraits({c.dialect, c.options.extension}).isNativeMySql) return;
  constexpr std::size_t maxNesting = 63;
  struct Depth {
    std::size_t levels = 0;
    SourceRange origin;
  };
  std::vector<Depth> depths(c.model.queries.size() + 1);
  for (const auto id : bindingOrder) {
    checkStop(c);
    const auto &query = c.model.at(id - 1);
    if (query.kind != StatementKind::Select) continue;
    auto &depth = depths[id];
    const auto include = [&](QueryId child, std::size_t additional, SourceRange origin) {
      if (!child || child >= depths.size()) return;
      const auto levels = std::min(maxNesting + 1, depths[child].levels + additional);
      if (levels > depth.levels) depth = {levels, origin};
    };
    // The server expands only CTEs referenced by a query. UNION arms belong
    // to the same query level, and a recursive working table is already bound.
    if (query.setOperation) {
      include(query.setOperation->left, 0, query.setOperation->origin);
      include(query.setOperation->right, 0, query.setOperation->origin);
    }
    for (const auto &table : query.tables)
      if (!table.pseudo && !table.workingTableOf)
        include(table.query, 1, table.sourceNameOrigin);
    for (const auto &expression : query.expressions)
      include(expression.query, 1, expression.origin);
  }
  for (const auto id : c.model.roots) {
    const auto &depth = depths.at(id);
    if (depth.levels > maxNesting)
      c.report(DiagnosticCode::InvalidQueryShape, depth.origin.end > depth.origin.begin ?
                   depth.origin : c.model.at(id - 1).origin,
               "this query exceeds MySQL's maximum of 63 nested SELECT levels");
  }
}
void validateTimescaleContinuousAggregates(Compilation &c) {
  for (const auto &statement : c.model.queries) {
    checkStop(c);
    if (!statement.ddl || !statement.ddl->timescaleContinuousAggregate || !statement.source) continue;
    const auto &query = c.model.at(statement.source - 1);
    const auto isBucket = [&](ExprId id) {
      const auto &value = query.expressions.at(id);
      if (value.kind != ExprKind::Call || value.name.empty()) return false;
      const auto name = asciiUpper(value.name.back());
      return name == "TIME_BUCKET" || name == "TIME_BUCKET_NG";
    };
    std::set<std::string_view> bucketAliases;
    for (const auto &projection : query.projections)
      if (!projection.alias.empty() && isBucket(projection.expression))
        bucketAliases.insert(projection.alias);
    const bool bucket = std::any_of(query.groupBy.begin(), query.groupBy.end(), [&](const auto id) {
      const auto &group = query.expressions.at(id);
      if (group.outputColumn && *group.outputColumn < query.projections.size())
        return isBucket(query.projections[*group.outputColumn].expression);
      if (!group.binding && group.kind == ExprKind::Name && group.name.size() == 1)
        return bucketAliases.count(group.name.front()) != 0;
      return isBucket(id);
    });
    if (!bucket)
      c.report(DiagnosticCode::InvalidQueryShape, statement.ddl->timescaleContinuousAggregate->origin,
               "a TimescaleDB continuous aggregate needs a time bucket in GROUP BY");
  }
}
void validateDoltHistoricalWrites(Compilation &c) {
  for (const auto &statement : c.model.queries) {
    checkStop(c);
    if (!statement.targetTable || *statement.targetTable >= statement.tables.size()) continue;
    const auto &target = statement.tables[*statement.targetTable];
    if (target.doltRevision && !target.doltRevision->ignoredOnCte)
      c.report(DiagnosticCode::InvalidQueryShape, target.doltRevision->origin,
               "Dolt history is read-only");
  }
}
void validateWarehouseQualify(Compilation &c) {
  for (const auto &query : c.model.queries) {
    if (!query.qualify) continue;
    if (c.options.extension == SqlExtension::BigQuery && query.tables.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "BigQuery QUALIFY requires a FROM clause");
      continue;
    }
    std::vector<ExprId> pending{query.qualify};
    for (const auto &projection : query.projections) pending.push_back(projection.expression);
    std::vector<bool> seen(query.expressions.size());
    bool window = false;
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      if (!id || seen.at(id)) continue;
      seen[id] = true;
      const auto &expression = query.expressions[id];
      if (expression.extraOrEmpty().window) {
        window = true;
        break;
      }
      pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
    }
    if (!window)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "QUALIFY requires a window function in the SELECT list or predicate");
  }
}
void validateFabricWarehouseQualify(Compilation &c) {
  for (const auto &query : c.model.queries) {
    if (!query.qualify) continue;
    struct Reference { ExprId expression; bool inAlias; };
    std::vector<Reference> pending{{query.qualify, false}};
    std::vector<unsigned char> seen(query.expressions.size());
    bool window = false;
    while (!pending.empty()) {
      checkStop(c);
      const auto [id, inAlias] = pending.back();
      pending.pop_back();
      const auto bit = inAlias ? 2 : 1;
      if (!id || (seen.at(id) & bit)) continue;
      seen[id] |= bit;
      const auto &expression = query.expressions[id];
      if (expression.extraOrEmpty().window) {
        window = true;
        continue;
      }
      if (!inAlias && builtinAggregate(expression, c.dialect))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Fabric Warehouse QUALIFY requires OVER for an aggregate in its predicate");
      if (expression.outputColumn && *expression.outputColumn < query.projections.size())
        pending.push_back({query.projections[*expression.outputColumn].expression, true});
      for (const auto child : expression.operands) pending.push_back({child, inAlias});
    }
    if (!window)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "Fabric Warehouse QUALIFY must reference a window function or its projection alias");
  }
}
void validateRedshift(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.qualify && query.tables.size() == 1 && query.tables.front().alias.empty() &&
        !query.where && query.groupBy.empty() && !query.having)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[query.qualify].origin,
               "Redshift requires a relation alias when QUALIFY follows FROM directly");
    if (!query.ddl || !query.ddl->redshiftLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.redshiftLayout;
    if (layout.distribution && (*layout.distribution == RedshiftDistribution::Key) !=
        layout.distributionKey.has_value())
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin,
               "DISTSTYLE KEY and DISTKEY must be used together when DISTSTYLE is explicit");
    std::unordered_set<std::string> declared, sortKeys;
    for (const auto &column : ddl.definitions) declared.insert(column.name);
    const auto checkColumn = [&](const std::string &key) {
      if (!declared.empty() && !declared.count(key))
        c.report(DiagnosticCode::UnknownColumn, layout.origin, "unknown Redshift table layout column: " + key);
    };
    if (layout.distributionKey) checkColumn(*layout.distributionKey);
    for (const auto &key : layout.sortKeys) {
      checkColumn(key);
      if (!sortKeys.insert(key).second)
        c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "duplicate Redshift sort key: " + key);
    }
  }
}
void validateSpannerPostgres(Compilation &c) {
  using Action = ConflictAction;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind == StatementKind::Create && query.ddl && query.ddl->object == ObjectKind::Table) {
      const auto primary = [](const auto &constraints) {
        return std::any_of(constraints.begin(), constraints.end(),
                           [](const auto &constraint) { return constraint.kind == ConstraintKind::PrimaryKey; });
      };
      const auto &ddl = *query.ddl;
      if (!primary(ddl.constraints) && std::none_of(ddl.definitions.begin(), ddl.definitions.end(),
              [&](const auto &column) { return primary(column.constraints); }))
        c.report(DiagnosticCode::InvalidQueryShape, query.origin, "Spanner CREATE TABLE requires a primary key");
    }
    const auto *table = query.targetTable ? query.tables[*query.targetTable].definition.get() : nullptr;
    if (query.kind == StatementKind::Update && table && table->primaryKeyKnown)
      for (const auto &assignment : query.assignments)
        for (const auto id : assignment.targets) {
          const auto &column = query.expressions.at(id);
          if (!column.name.empty() &&
              std::find(table->primaryKey.begin(), table->primaryKey.end(), column.name.back()) != table->primaryKey.end())
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Spanner cannot update primary-key columns");
        }
    if (query.conflicts.empty()) continue;
    const auto &conflict = query.conflicts.front();
    if (table && table->primaryKeyKnown && !table->primaryKey.empty() && !conflict.targets.empty()) {
      const std::set<std::string> key(table->primaryKey.begin(), table->primaryKey.end());
      std::set<std::string> selected;
      for (const auto &target : conflict.targets) {
        const auto &name = query.expressions.at(target.expression).name;
        if (!name.empty()) selected.insert(name.back());
      }
      if (selected != key || selected.size() != conflict.targets.size())
        c.report(DiagnosticCode::InvalidQueryShape, conflict.origin,
                 "Spanner ON CONFLICT must target all primary-key columns");
    }
    if (conflict.action != Action::Update) continue;
    std::set<std::string> assigned;
    for (const auto &assignment : conflict.assignments) {
      if (assignment.targets.empty()) continue;
      const auto &input = query.expressions.at(assignment.value);
      const auto &target = query.expressions.at(assignment.targets.front());
      const bool sameExcluded = assignment.targets.size() == 1 && !target.name.empty() &&
          input.kind == ExprKind::Name && input.name.size() == 2 &&
          input.name.front() == "excluded" && input.name.back() == target.name.back();
      if (!sameExcluded)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Spanner ON CONFLICT assignments must use the same column of EXCLUDED");
      if (!target.name.empty()) assigned.insert(target.name.back());
    }
    if (!query.columns.empty() && assigned != std::set<std::string>(query.columns.begin(), query.columns.end()))
      c.report(DiagnosticCode::InvalidQueryShape, conflict.origin,
               "Spanner ON CONFLICT DO UPDATE must assign every inserted column");
  }
}
void validateYashanTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || !query.ddl->yashanTable) continue;
    const auto &ddl = *query.ddl;
    const auto &table = *ddl.yashanTable;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    if (table.organization == YashanTableOrganization::Lsc && ddl.temporary)
      report(table.organizationOrigin, "YashanDB temporary tables cannot use LSC storage");
    if (table.organization && *table.organization != YashanTableOrganization::Lsc) {
      if (!table.sortColumns.empty()) report(table.sortOrigin, "YashanDB table sorting requires LSC storage");
      if (!table.maintenance.empty()) report(table.maintenance.front().origin, "YashanDB maintenance options require LSC storage");
    }
    std::set<std::string_view> columns, seen;
    for (const auto &column : ddl.definitions) columns.insert(column.name);
    for (std::size_t i = 0; i < table.sortColumns.size(); ++i) {
      checkStop(c);
      const auto &column = table.sortColumns[i];
      const auto origin = table.sortColumnOrigins[i];
      if (!seen.insert(column).second)
        report(origin, "duplicate YashanDB sort column: " + column);
      else if (!columns.empty() && !columns.count(column))
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown YashanDB sort column: " + column);
    }
  }
}

void validateKwDbTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || !query.ddl->kwDbTimeSeriesTable) continue;
    const auto &ddl = *query.ddl;
    const auto &table = *ddl.kwDbTimeSeriesTable;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    if (ddl.definitions.size() < 2)
      report(table.origin, "KWDB time-series tables require a timestamp and another data column");
    if (!ddl.definitions.empty()) {
      const auto &time = ddl.definitions.front();
      const auto type = resolveDeclaredType(time.type, c.model.sourceProfile()).type;
      if (type.family != TypeFamily::Timestamp || type.arrayDimensions || time.nullable != false)
        report(time.origin, "the first KWDB data column must be a non-null timestamp");
    }
    if (table.tags.size() > 128) report(table.origin, "KWDB permits at most 128 tags per table");
    if (table.primaryTags.size() > 4) report(table.origin, "KWDB permits at most four primary tags per table");
    std::set<std::string_view> columns, seen;
    for (const auto &column : ddl.definitions) columns.insert(column.name);
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::map<std::string_view, const Column *> tags;
    for (const auto &tag : table.tags) {
      checkStop(c);
      if (columns.count(tag.name) || !tags.emplace(tag.name, &tag).second)
        report(tag.origin, "duplicate KWDB data or tag column: " + tag.name);
      const auto type = resolveDeclaredType(tag.type, c.model.sourceProfile()).type;
      const auto name = asciiUpper(tag.type.name.back());
      if (type.family == TypeFamily::Timestamp || type.arrayDimensions || name == "NVARCHAR" || name == "GEOMETRY")
        report(tag.origin, "this data type is unavailable for KWDB tags: " + name);
    }
    for (std::size_t i = 0; i < table.primaryTags.size(); ++i) {
      checkStop(c);
      const auto &name = table.primaryTags[i];
      const auto origin = table.primaryTagOrigins[i];
      const auto tag = tags.find(name);
      if (!seen.insert(name).second) {
        report(origin, "duplicate KWDB primary tag: " + name);
      } else if (tag == tags.end()) {
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown KWDB primary tag: " + name);
      } else {
        const auto type = resolveDeclaredType(tag->second->type, c.model.sourceProfile()).type;
        if (tag->second->nullable != false)
          report(origin, "KWDB primary tags must be declared NOT NULL");
        if (type.family == TypeFamily::Floating || type.family == TypeFamily::VarBinary)
          report(origin, "floating-point and variable binary types are unavailable for KWDB primary tags");
        if (type.family == TypeFamily::VarCharacter && type.length && *type.length > 128)
          report(origin, "KWDB variable character primary tags permit at most 128 bytes");
      }
    }
  }
}

void validateEmbeddedJavaTables(Compilation &c) {
  const bool derby = dialectSemanticTraits(c.dialect).isDerby;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (derby && query.ddl &&
        ((query.kind == StatementKind::Alter && query.ddl->object == ObjectKind::Table) ||
         (query.kind == StatementKind::Create && query.ddl->object == ObjectKind::Index))) {
      if (std::any_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
            return table.definition && table.definition->sessionTemporary;
          }))
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "Derby declared temporary tables cannot be altered or indexed");
    }
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    if (ddl.hasExt<DerbyTemporaryTable>()) {
      if (ddl.name.size() != 2 || ddl.name.front() != "SESSION")
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "Derby declared temporary tables must use the SESSION schema");
      for (const auto &constraint : ddl.constraints)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "Derby declared temporary tables cannot have table constraints");
      for (const auto &column : ddl.definitions) {
        checkStop(c);
        if (column.identity != IdentityKind::None || !column.constraints.empty())
          c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                   "Derby declared temporary tables cannot have identity columns or column constraints");
        if (column.type.name.size() == 1) {
          const auto name = asciiUpper(column.type.name.front());
          if (name == "BLOB" || name == "CLOB" || name == "LONG")
            c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
                     "Derby declared temporary tables cannot contain long or LOB columns");
        }
      }
      continue;
    }
    bool hasIdentity = false;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (column.identity == IdentityKind::None) continue;
      const auto report = [&](SourceRange range, std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
      };
      if (std::exchange(hasIdentity, true)) report(column.origin, "only one identity column is permitted per table");
      const auto type = resolveDeclaredType(column.type, c.dialect);
      const bool integer = type.type.family == TypeFamily::Integer && !type.type.arrayDimensions;
      const bool decimal = !derby && type.type.family == TypeFamily::Decimal &&
          type.type.scale.value_or(0) == 0 && !type.type.arrayDimensions;
      if (!integer && !decimal && type.type.family != TypeFamily::Unknown)
        report(column.origin, derby ? "Derby identity columns require SMALLINT, INTEGER or BIGINT" :
              "HyperSQL identity columns require an integer or a decimal with zero scale");
      const auto parse = [&](ExprId id) -> std::optional<std::int64_t> {
        const auto &value = query.expressions.at(id);
        const auto &magnitude = value.kind == ExprKind::Unary ? query.expressions.at(value.operands.front()) : value;
        const auto number = value.kind == ExprKind::Unary && value.value == "-" ? "-" + magnitude.value : magnitude.value;
        std::int64_t parsed = 0;
        const auto end = number.data() + number.size();
        const auto result = std::from_chars(number.data(), end, parsed);
        if (result.ec == std::errc{} && result.ptr == end) return parsed;
        report(value.origin, "identity sequence option is outside the signed 64-bit range");
        return {};
      };
      if (column.identityStart) {
        if (const auto start = parse(column.identityStart); start && integer && type.type.bits && *type.type.bits < 64) {
          const auto limit = std::int64_t{1} << (*type.type.bits - 1);
          if (*start < -limit || *start >= limit)
            report(query.expressions.at(column.identityStart).origin, "identity start is outside the column type range");
        }
      }
      if (column.identityIncrement) {
        if (const auto step = parse(column.identityIncrement); derby && step == 0)
          report(query.expressions.at(column.identityIncrement).origin, "Derby identity increment cannot be zero");
      }
    }
  }
}

void validateIgniteZone(Compilation &c, const ModelStatement &query) {
  const auto &zone = *query.ddl->igniteZone;
  const bool creating = query.kind == StatementKind::Create;
  const bool altering = query.kind == StatementKind::Alter;
  if (creating && (zone.storageProfiles.empty() ||
      std::all_of(zone.storageProfiles.begin(), zone.storageProfiles.end(),
                  [](const auto &profile) { return profile.name.empty(); })))
    c.report(DiagnosticCode::InvalidQueryShape, zone.origin, "Ignite CREATE ZONE requires storage profiles");
  if (altering && !zone.storageProfiles.empty())
    c.report(DiagnosticCode::InvalidQueryShape, zone.storageProfiles.front().origin,
             "Ignite ALTER ZONE cannot change storage profiles");
  using Parameter = IgniteZoneParameter;
  std::set<Parameter> seen;
  std::optional<std::int64_t> replicas = creating ? std::optional<std::int64_t>{1} : std::nullopt;
  const IgniteZoneOption *quorum = nullptr;
  for (const auto &option : zone.options) {
    checkStop(c);
    const auto parameter = igniteZoneParameterName(option.kind);
    const auto report = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, option.origin, std::move(message));
    };
    if (!seen.insert(option.kind).second) {
      report(std::string("duplicate Ignite zone parameter: ") + parameter);
      continue;
    }
    if (altering && (option.kind == Parameter::Partitions || option.kind == Parameter::Consistency)) {
      report(std::string("Ignite ALTER ZONE cannot change ") + parameter);
      continue;
    }
    if (option.kind == Parameter::Consistency) {
      const auto &mode = std::get<std::string>(option.value);
      if (mode != "STRONG_CONSISTENCY" && mode != "HIGH_AVAILABILITY")
        report("Ignite consistency mode must be STRONG_CONSISTENCY or HIGH_AVAILABILITY");
    }
    if (option.kind == Parameter::Replicas) {
      if (const auto *value = std::get_if<std::int64_t>(&option.value)) replicas = *value;
      else replicas = std::numeric_limits<std::int32_t>::max();
    }
    if (option.kind == Parameter::Quorum) quorum = &option;
    if (const auto *value = std::get_if<std::int64_t>(&option.value)) {
      const auto min = option.kind == Parameter::ScaleUp || option.kind == Parameter::ScaleDown ? 0 : 1;
      const auto max = option.kind == Parameter::Partitions ? 65000 : std::numeric_limits<std::int32_t>::max();
      if (*value < min || *value > max)
        report(std::string(parameter) + " must be between " + std::to_string(min) + " and " + std::to_string(max));
    }
  }
  if (quorum && replicas && *replicas >= 1 && *replicas <= std::numeric_limits<std::int32_t>::max()) {
    const auto value = std::get<std::int64_t>(quorum->value);
    const auto min = std::min<std::int64_t>(2, *replicas);
    const auto max = std::max(min, (*replicas + 1) / 2);
    if (value >= 1 && (value < min || value > max))
      c.report(DiagnosticCode::InvalidQueryShape, quorum->origin,
               "Ignite quorum size must be between " + std::to_string(min) +
               " and " + std::to_string(max) + " for the supplied replica count");
  }
}

void validateIgniteIndex(Compilation &c, const ModelStatement &query) {
  std::set<std::string_view> columns;
  for (const auto &key : query.ddl->keys) {
    checkStop(c);
    const auto &expression = query.expressions.at(key.expression);
    if (!columns.insert(expression.name.front()).second)
      c.report(DiagnosticCode::DuplicateAlias, expression.origin,
               "duplicate Ignite index column: " + expression.name.front());
  }
}

void validateIgniteTables(Compilation &c) {
  const bool legacy = dialectSemanticTraits(c.dialect).isIgnite2;
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl && query.ddl->igniteZone) validateIgniteZone(c, query);
    if (query.ddl && query.ddl->hasExt<IgniteSecondaryIndex>()) validateIgniteIndex(c, query);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    using Constraint = BasicConstraint<std::string, std::vector<std::string>>;
    const Constraint *primary = nullptr;
    const auto report = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    const auto constraint = [&](const Constraint &item) {
      if (item.kind != ConstraintKind::PrimaryKey) {
        report(item.origin, "Ignite CREATE TABLE supports PRIMARY KEY as its table constraint");
      } else if (primary) {
        report(item.origin, "Ignite CREATE TABLE accepts a single primary key");
      } else {
        primary = &item;
      }
    };
    for (const auto &item : ddl.constraints) constraint(item);
    std::set<std::string_view> columns;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (!columns.insert(column.name).second)
        report(column.origin, "duplicate Ignite column: " + column.name);
      if (legacy && (column.name == "_KEY" || column.name == "_VAL"))
        report(column.origin, "Ignite 2 reserves the _KEY and _VAL columns");
      for (const auto &item : column.constraints) constraint(item);
    }
    if (!primary) {
      report(query.origin, "Ignite CREATE TABLE requires a primary key");
      continue;
    }
    std::set<std::string_view> key;
    for (const auto &column : primary->columns) {
      if (!columns.count(column))
        c.report(DiagnosticCode::UnknownColumn, primary->origin, "unknown Ignite primary-key column: " + column);
      else if (!key.insert(column).second)
        report(primary->origin, "duplicate Ignite primary-key column: " + column);
    }
    if (legacy && key.size() == columns.size())
      report(primary->origin, "Ignite 2 CREATE TABLE requires at least one non-key column");
    if (!ddl.igniteTable) continue;
    const auto &layout = *ddl.igniteTable;
    for (const auto &option : layout.cacheOptions) {
      if (option.name != "AFFINITY_KEY") continue;
      auto name = option.value;
      const bool quoted = name.size() > 1 && name.front() == '\'' && name.back() == '\'';
      if (quoted) name = name.substr(1, name.size() - 2);
      if (!quoted && !columns.count(name)) name = asciiUpper(name);
      if (!columns.count(name))
        c.report(DiagnosticCode::UnknownColumn, option.origin, "unknown Ignite 2 affinity column: " + name);
      else if (!key.count(name))
        report(option.origin, "Ignite 2 affinity column must be part of the primary key: " + name);
    }
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < layout.colocation.size(); ++i) {
      const auto &name = layout.colocation[i];
      const auto range = layout.colocationOrigins[i];
      if (!columns.count(name))
        c.report(DiagnosticCode::UnknownColumn, range, "unknown Ignite 3 colocation column: " + name);
      else if (!key.count(name))
        report(range, "Ignite 3 colocation column must be part of the primary key: " + name);
      else if (!seen.insert(name).second)
        report(range, "duplicate Ignite 3 colocation column: " + name);
    }
  }
}

void validateIoTDbTables(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    std::unordered_set<std::string> seen;
    bool hasTime = false;
    for (const auto &column : query.ddl->definitions) {
      checkStop(c);
      if (!seen.insert(column.name).second)
        c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                 "IoTDB column names must be distinct: " + column.name);
      const auto type = column.type.name.empty() ? std::string{} : asciiUpper(column.type.name.back());
      if (column.iotDbRole == IoTDbColumnRole::Time) {
        if (hasTime)
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB tables have a single time column");
        if (type != "TIMESTAMP")
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB TIME columns require TIMESTAMP");
        if (column.name != "time" && c.options.nativeProductVersion && !c.options.nativeProductVersion->couldMeet(2, 0, 8))
          c.report(DiagnosticCode::UnsupportedVersion, column.origin, "IoTDB custom time column names require 2.0.8 or later");
        hasTime = true;
      } else if ((column.iotDbRole == IoTDbColumnRole::Tag || column.iotDbRole == IoTDbColumnRole::Attribute) &&
                 type != "STRING") {
        c.report(DiagnosticCode::InvalidQueryShape, column.origin, "IoTDB TAG and ATTRIBUTE columns require STRING");
      }
    }
  }
}

std::optional<long double> tdengineNanosecondFactor(char unit) {
  switch (unit) {
  case 'b': return 1;
  case 'u': return 1000;
  case 'a': return 1000000;
  case 's': return 1000000000;
  case 'm': return 60000000000.0L;
  case 'h': return 3600000000000.0L;
  case 'd': return 86400000000000.0L;
  case 'w': return 604800000000000.0L;
  default: return {};
  }
}

void validateTdengine(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.ddl && query.ddl->tdengineSuperTable) {
      const auto &ddl = *query.ddl;
      if (ddl.definitions.size() < 2 || ddl.tdengineTags.empty())
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "TDengine supertables require a timestamp, a data column and a tag");
      if (!ddl.definitions.empty()) {
        const auto &timestamp = ddl.definitions.front();
        if (timestamp.type.name.size() != 1 || asciiUpper(timestamp.type.name.front()) != "TIMESTAMP")
          c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
                   "the first TDengine supertable column must be TIMESTAMP");
      }
      std::unordered_set<std::string> names;
      for (const auto &column : ddl.definitions) names.insert(asciiUpper(column.name));
      for (const auto &tag : ddl.tdengineTags) {
        checkStop(c);
        if (!names.insert(asciiUpper(tag.name)).second)
          c.report(DiagnosticCode::InvalidQueryShape, tag.origin,
                   "TDengine tags and data columns must have distinct names");
      }
    }

    const bool window = query.ext().tdengineWindow && query.ext().tdengineWindow->interval.has_value();
    bool aggregate = false;
    for (const auto &expression : query.expressions) {
      checkStop(c);
      if (expression.kind != ExprKind::Call || expression.name.empty()) continue;
      if (expression.value == "KEYWORD" &&
          (expression.name.front() == "_WSTART" || expression.name.front() == "_WEND" ||
           expression.name.front() == "_WDURATION")) {
        if (!window)
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "TDengine window columns require an interval window");
      } else if (const auto builtin = builtinOperator(c.dialect, expression.name, expression.nameQuoted,
                                                     expression.argumentCount())) {
        aggregate |= builtin->kind == RoutineKind::Aggregate;
      } else {
        aggregate = true; // An unresolved UDF may be an aggregate.
      }
    }
    if (!window) continue;
    const auto &options = *query.ext().tdengineWindow;
    const auto interval = *options.interval;
    if (!aggregate)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin,
               "TDengine INTERVAL requires an aggregate expression");
    const auto intervalFactor = tdengineNanosecondFactor(interval.unit);
    if (options.sliding) {
      const auto sliding = *options.sliding;
      const auto factor = tdengineNanosecondFactor(sliding.unit);
      if (!factor || (intervalFactor && sliding.amount * *factor > interval.amount * *intervalFactor))
        c.report(DiagnosticCode::InvalidQueryShape, sliding.origin,
                 "TDengine SLIDING requires a fixed duration no larger than the interval");
    }
    if (options.offset) {
      const auto offset = *options.offset;
      const auto factor = tdengineNanosecondFactor(offset.unit);
      if ((offset.unit == interval.unit && offset.amount >= interval.amount) ||
          (intervalFactor && factor && offset.amount * *factor >= interval.amount * *intervalFactor))
        c.report(DiagnosticCode::InvalidQueryShape, offset.origin,
                 "TDengine interval offset must be smaller than the interval");
    }
    if (!options.fillMode.empty() && options.fillMode != "NONE" && !query.where &&
        query.tables.size() == 1 && !query.tables.front().query)
      c.report(DiagnosticCode::InvalidQueryShape, options.origin,
               "TDengine FILL requires a bounded timestamp range");
  }
}

void validateQuestDbQueries(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ext().questDbLatest) continue;
    const TableDefinition *table = nullptr;
    if (query.tables.size() == 1 && !query.tables.front().query)
      table = query.tables.front().definition.get();
    const auto &latest = *query.ext().questDbLatest;
    const auto &timestamp = query.expressions.at(latest.timestamp);
    const auto &timestampType = c.model.types.get(timestamp.sqlType);
    if ((timestampType.family != TypeFamily::Unknown && timestampType.family != TypeFamily::Timestamp) ||
        timestampType.arrayDimensions) {
      c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
               "QuestDB LATEST ON requires TIMESTAMP or TIMESTAMP_NS");
    } else if (table && table->questDbTimestamp &&
               (table->questDbTimestamp->empty() || asciiUpper(*table->questDbTimestamp) != asciiUpper(timestamp.name.back()))) {
      c.report(DiagnosticCode::InvalidQueryShape, timestamp.origin,
               "QuestDB LATEST ON must use the table's designated timestamp");
    }
    for (const auto key : latest.keys) {
      const auto &expression = query.expressions.at(key);
      const auto &type = c.model.types.get(expression.sqlType);
      if (type.arrayDimensions || type.family == TypeFamily::Decimal || type.family == TypeFamily::Binary ||
          type.family == TypeFamily::VarBinary || type.family == TypeFamily::Bytes)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "QuestDB LATEST ON keys cannot use array, decimal or binary types");
    }
  }
}

void validateInfluxGapFill(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.where || query.tables.size() != 1 || query.tables.front().query) continue;
    for (const auto &expression : query.expressions) {
      if (expression.kind == ExprKind::Call && expression.name.size() == 1 &&
          asciiUpper(expression.name.front()) == "DATE_BIN_GAPFILL")
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "InfluxDB date_bin_gapfill requires lower and upper time bounds");
    }
  }
}

void validatePhoenixUpsert(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.nativeUpsert || query.insertSource != InsertSource::Values) continue;
    for (const auto &row : query.rows) {
      auto pending = row;
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        const auto &value = query.expressions.at(id);
        if (value.kind == ExprKind::Name || value.kind == ExprKind::Default ||
            value.kind == ExprKind::Star || value.query || value.extraOrEmpty().window) {
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "Phoenix UPSERT VALUES requires constant expressions or bind parameters");
          continue;
        }
        pending.insert(pending.end(), value.operands.begin(), value.operands.end());
      }
    }
    if (!query.target || !query.target->definition || !query.target->definition->primaryKeyKnown) continue;
    const auto &definition = *query.target->definition;
    for (const auto &arm : query.conflicts)
      for (const auto &assignment : arm.assignments)
        for (const auto target : assignment.targets) {
          checkStop(c);
          const auto &column = query.expressions.at(target);
          if (!column.name.empty() &&
              std::find(definition.primaryKey.begin(), definition.primaryKey.end(), column.name.back()) !=
                  definition.primaryKey.end())
            c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                     "Phoenix ON DUPLICATE KEY UPDATE cannot assign a primary key column");
        }
  }
}
void validateDatabendClustering(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->lakehouseLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.lakehouseLayout;
    if (layout.clustering.empty()) continue;
    if (!ddl.engine.empty() && ddl.engine != "FUSE")
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Databend clustering requires the FUSE table engine");
    if (layout.clusteringMethod == LakehouseClustering::Hilbert &&
        (layout.clustering.size() < 2 || layout.clustering.size() > 5))
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Databend HILBERT clustering requires two to five dimensions");
    for (const auto key : layout.clustering) {
      std::vector<ExprId> pending{key};
      std::unordered_set<ExprId> seen;
      bool hasColumn = false, invalid = false;
      while (!pending.empty()) {
        checkStop(c);
        const auto id = pending.back();
        pending.pop_back();
        if (!id || !seen.insert(id).second) continue;
        const auto &expression = query.expressions.at(id);
        hasColumn |= expression.kind == ExprKind::Name;
        invalid |= expression.kind == ExprKind::Subquery || expression.kind == ExprKind::Exists ||
                   expression.kind == ExprKind::Parameter || bool(expression.extraOrEmpty().window);
        pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
      }
      if (!hasColumn || invalid)
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(key).origin,
                 "Databend clustering keys must use table columns without parameters, windows or subqueries");
    }
  }
}
} // namespace
void validateModelSemantics(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  runModelSemanticsPass(c);
  if (isDb2ForI(c.options.extension)) validateDb2iRecordNumbers(c);
  validateGroupingSemantics(c);
  validateMySqlReadNesting(c, bindingOrder);
  if (c.options.extension == SqlExtension::TimescaleDb) validateTimescaleContinuousAggregates(c);
  if (c.options.extension == SqlExtension::Dolt || c.options.extension == SqlExtension::Doltgres)
    validateDoltHistoricalWrites(c);
  const auto traits = dialectSemanticTraits({c.dialect, c.options.extension});
  if (traits.validatesWarehouseQualify) validateWarehouseQualify(c);
  if (c.options.extension == SqlExtension::FabricWarehouse) validateFabricWarehouseQualify(c);
  if (c.options.extension == SqlExtension::Redshift) validateRedshift(c);
  if (c.options.extension == SqlExtension::SpannerPostgres) validateSpannerPostgres(c);
  if (traits.isDatabend) validateDatabendClustering(c);
  if (traits.isPhoenix) validatePhoenixUpsert(c);
  if (traits.isInfluxDb3) validateInfluxGapFill(c);
  if (traits.isIoTDbTable) validateIoTDbTables(c);
  if (traits.isTdengine) validateTdengine(c);
  if (isIgniteSql(c.dialect)) validateIgniteTables(c);
  if (c.options.extension == SqlExtension::SingleStore) validateSingleStoreLayouts(c);
  if (isEmbeddedJavaSql(c.dialect)) validateEmbeddedJavaTables(c);
  if (c.options.extension == SqlExtension::YashanDb) validateYashanTables(c);
  if (c.options.extension == SqlExtension::KwDb) validateKwDbTables(c);
  if (c.options.extension == SqlExtension::GBase8s) validateGBase8sLayouts(c);
  if (c.options.extension == SqlExtension::XuguDb) validateXuguPartitions(c);
  if (c.options.extension == SqlExtension::GoldenDb) validateGoldenDistribution(c);
  if (c.options.extension == SqlExtension::SunDb) validateSunDbLayouts(c);
  if (c.options.extension == SqlExtension::Vastbase) validateVastbaseLayouts(c);
  if (c.options.extension == SqlExtension::Oscar) validateOscarIndexNames(c);
  if (c.options.extension == SqlExtension::ManticoreSearch) validateManticore(c);
  if (c.options.extension == SqlExtension::Inceptor || c.options.extension == SqlExtension::ArgoDb)
    validateTranswarpLayouts(c);
  if (c.options.extension == SqlExtension::TdSql || c.options.extension == SqlExtension::OpenTenBase ||
      c.options.extension == SqlExtension::PolarDbX) validateShardLayouts(c);
}
void validateTypedDialectSemantics(Compilation &c) {
  const auto traits = dialectSemanticTraits({c.dialect, c.options.extension});
  if (c.options.extension == SqlExtension::Spanner || c.options.extension == SqlExtension::SpannerPostgres)
    validateSpannerChangeReads(c);
  if (traits.isCouchbaseSql) validateCouchbaseSqlPagination(c);
  if (c.options.extension == SqlExtension::Vitess) validateVitessBinds(c);
  if (c.options.extension == SqlExtension::AuroraDsql) validateAuroraDsqlStorage(c);
  if (traits.isFlink) validateFlinkLayouts(c);
  if (traits.isVertica) validateVerticaProjectionSemantics(c);
  if (traits.isYdb) validateYdbNumericLiterals(c);
  if (traits.isCassandra) validateCqlSemantics(c);
  if (c.options.extension == SqlExtension::GBase8s)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (!query.ddl || !query.ddl->gbase8sLayout || !query.ddl->gbase8sLayout->fragmentation) continue;
      for (const auto &entry : query.ddl->gbase8sLayout->fragmentation->entries) {
        if (!entry.predicate) continue;
        const auto &value = query.expressions.at(entry.predicate);
        const auto &type = c.model.types.get(value.sqlType);
        if (type.family != TypeFamily::Unknown && (type.family != TypeFamily::Boolean || type.arrayDimensions))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GBase 8s fragment expression must be a predicate");
      }
    }
  if (c.options.extension == SqlExtension::RisingWave)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (!query.ddl || !query.ddl->risingWaveWatermark) continue;
      const auto &watermark = *query.ddl->risingWaveWatermark;
      const auto &value = query.expressions.at(watermark.expression);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
          ((type.family != TypeFamily::Timestamp &&
            !((watermark.withTtl || query.ddl->risingWaveAppendOnly) && (type.family == TypeFamily::Integer || type.family == TypeFamily::Date))) ||
           type.arrayDimensions))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "RisingWave watermark expression must return a timestamp");
    }
  validateCockroachHistoricalReads(c);
  if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::MySqlSpecialIndex))
    runMySqlSpecialIndexChecks(c);
  if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::MySqlFullTextSearch))
    runMySqlFullTextSearchChecks(c);
  if (traits.isH2) validateH2TypedTables(c);
  if (traits.isHsqlDb) validateHsqlDbHistoricalBounds(c);
  if (traits.isTeradata) validateTeradataSamples(c);
  if (traits.isQuestDb) validateQuestDbQueries(c);
  if (c.options.extension == SqlExtension::DuckDb) validateDuckDbLambdas(c);
  if (traits.isSqlite) validateSqliteJsonWalks(c);
  if (traits.isPostgres) {
    validatePostgresJsonSemantics(c);
    if (usesCoreSqlGrammar(c.options.extension) || c.options.extension == SqlExtension::SpannerPostgres)
      validatePostgresGeneratedColumns(c);
  }
  if (traits.isOracle)
    for (const auto &query : c.model.queries) {
      checkStop(c);
      if (query.ddl && query.ddl->oracleDomainIndex && query.ddl->keys.size() == 1) {
        const auto &type = query.ddl->oracleDomainIndex->type;
        if (type.size() == 2 && type[0] == "CTXSYS" && type[1] == "CONTEXT") {
          const auto &column = query.expressions.at(query.ddl->keys.front().expression);
          const auto family = c.model.types.get(column.sqlType).family;
          if (family == TypeFamily::Integer || family == TypeFamily::Numeric ||
              family == TypeFamily::Decimal || family == TypeFamily::Floating)
            c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Oracle Text CONTEXT requires a document column");
        }
      }
      if (!query.transaction || !query.transaction->oracleTransactionName) continue;
      const auto &name = *query.transaction->oracleTransactionName;
      // The server character set determines the byte length of non-ASCII names.
      if (name.size() > 255 && std::all_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 128; }))
        c.report(DiagnosticCode::InvalidQueryShape, query.transaction->oracleTransactionNameRange,
                 "Oracle transaction names may use up to 255 bytes");
    }
  if (traits.isSqlServer) {
    const auto validateLanguage = [&](const ModelExpression &language) {
      if (language.kind == ExprKind::BinaryLiteral && language.value.size() > 8)
        c.report(DiagnosticCode::InvalidQueryShape, language.origin,
                 "SQL Server full-text hexadecimal language LCID accepts up to eight digits");
    };
    for (const auto &query : c.model.queries) {
      for (const auto &table : query.tables)
        if (table.sqlServerFunction && table.sqlServerFunction->fullText &&
            table.sqlServerFunction->fullText->language)
          validateLanguage(query.expressions.at(table.sqlServerFunction->arguments.at(1)));
      for (const auto &e : query.expressions) {
        if (!e.sqlServerOrEmpty().fullText) continue;
        checkStop(c);
        if (e.operands.size() == 3) validateLanguage(query.expressions.at(e.operands[2]));
        const auto &target = query.expressions.at(e.operands.front());
        const auto check = [&](const ModelExpression &column) {
          if (column.binding && !possibleSqlServerFullTextColumn(column.type, &c.model.types.get(column.sqlType)))
            c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                     "column type is ineligible for a SQL Server full-text index");
        };
        if (target.kind == ExprKind::Row)
          for (const auto id : target.operands) check(query.expressions.at(id));
        else if (target.kind == ExprKind::Name)
          check(target);
      }
    }
  }
  if (traits.isTiDb) {
    validateTiDbSnapshots(c);
    validateTiDbIndexPredicates(c);
  }
  if (!traits.isOracle) return;
  validateOracleFlashback(c);
  for (const auto &q : c.model.queries)
    for (const auto &table : q.tables) {
      if (!table.oracleRowSource) continue;
      checkStop(c);
      const auto &input = q.expressions.at(table.oracleRowSource->syntax.value);
      const auto &type = c.model.types.get(input.sqlType);
      const auto category = valueCategory(type);
      // Oracle 19c does not publish the macro marker with routine metadata.
      const bool possibleMacro = input.routineResolved && category == ValueType::String;
      if (!input.oracleOrEmpty().macroExpansion && !type.arrayDimensions &&
          !possibleMacro && category != ValueType::Unknown && category != ValueType::Null)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Oracle FROM requires a collection or a table function with rows");
    }
  for (const auto &q : c.model.queries)
    for (const auto id : {q.limit, q.offset}) {
      if (!id) continue;
      checkStop(c);
      const auto &bound = q.expressions.at(id);
      const auto &type = c.model.types.get(bound.sqlType);
      const auto numeric = [&] {
        if (type.arrayDimensions) return false;
        switch (type.family) {
        case TypeFamily::Unknown: case TypeFamily::Null:
        case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
        case TypeFamily::String: case TypeFamily::Character: case TypeFamily::VarCharacter:
          return true;
        case TypeFamily::Boolean:
          return c.options.oracleAtLeast(23);
        default:
          return false;
        }
      };
      if (!numeric())
        c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                 "Oracle row limiting requires a numeric or numerically convertible scalar expression");
    }
}
} // namespace quesail::sql::compiler
