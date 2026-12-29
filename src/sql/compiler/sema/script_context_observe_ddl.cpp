// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler {
std::optional<Diagnostic> applyTableAlterations(
    TableDefinition &table, const ModelDdl &ddl, DialectProfile profile,
    const std::function<bool(std::string_view, std::string_view)> &columnNameEquals) {
  const auto dialect = profile.dialect;
  const auto declarationProfile = profile.extension == SqlExtension::SapAse ||
      profile.extension == SqlExtension::Yellowbrick || profile.extension == SqlExtension::Babelfish ||
      profile.extension == SqlExtension::SapIq || profile.extension == SqlExtension::AuroraDsql ||
      profile.extension == SqlExtension::MariaDbOracle || profile.extension == SqlExtension::EdbAdvancedServer ||
      profile.extension == SqlExtension::MySqlNdb || profile.extension == SqlExtension::SpannerPostgres ||
      profile.extension == SqlExtension::Redshift || profile.extension == SqlExtension::Dameng || dialectScriptTraits(dialect).isH2
          ? profile : DialectProfile{dialect};
  if (dialectScriptTraits(dialect).isYdb)
    if (auto error = applyYdbIndexChanges(table, ddl)) return error;
  if (dialectScriptTraits(dialect).isOracle && (profile.extension == SqlExtension::None || profile.extension == SqlExtension::Dameng))
    if (auto error = alterOracleTableConstraints(table, ddl, profile.extension == SqlExtension::Dameng)) return error;
  if (dialectScriptTraits(dialect).isCnosDb)
    if (auto error = validateCnosDbTableAlteration(table, ddl)) return error;
  if (profile.extension == SqlExtension::AuroraDsql) {
    if (auto error = applyAuroraDsqlTableChanges(table, ddl)) return error;
    const bool metadataOnly = !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) {
          return action.kind == AlterKind::ValidateConstraint || action.kind == AlterKind::RenameConstraint ||
                 action.kind == AlterKind::SetConstraintTiming || action.kind == AlterKind::SetColumnStorage ||
                 action.kind == AlterKind::AddConstraint;
        });
    if (metadataOnly) return {};
  }
  if (const auto *lock = ddl.getExt<SapAseTableLock>()) {
    table.sapAseLockScheme = lock->scheme;
    if (ddl.actions.empty()) return {};
  }
  if (const auto *accessPtr = ddl.getExt<MonetDbTableAccess>()) {
    const auto &access = *accessPtr;
    if ((table.kindKnown && table.kind != ObjectKind::Table) ||
        (table.monetDbTableKind && *table.monetDbTableKind != MonetDbTableKind::Regular))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, access.origin,
                        "MonetDB table access changes require a regular table"};
    table.monetDbAccessMode = access.mode;
    return {};
  }
  if (dialectScriptTraits(dialect).isHsqlDb && (ddl.hsqlDbTemporal || table.hsqlDbTemporal)) {
    auto temporal = table.hsqlDbTemporal ? std::make_shared<HsqlDbTemporalCatalog>(*table.hsqlDbTemporal)
                                         : std::make_shared<HsqlDbTemporalCatalog>();
    if (ddl.hsqlDbTemporal) {
      const auto &operation = *ddl.hsqlDbTemporal;
      const auto reject = [&](std::string message) {
        return Diagnostic{DiagnosticCode::InvalidQueryShape, operation.origin, std::move(message)};
      };
      switch (operation.operation) {
      case HsqlDbTemporalOperation::AddPeriod:
        if (table.sessionTemporary) return reject("HyperSQL temporary tables cannot have a SYSTEM_TIME period");
        if (temporal->period) return reject("HyperSQL table already has a SYSTEM_TIME period");
        for (const auto &definition : ddl.definitions) {
          if (std::any_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
                return columnNameEquals(definition.name, column.name);
              })) return Diagnostic{DiagnosticCode::InvalidQueryShape, definition.origin,
                                    "HyperSQL ADD PERIOD requires new boundary columns"};
          table.columns.push_back(declaredColumn(definition, profile));
        }
        temporal->periodKnown = true;
        temporal->period = operation.period;
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::DropPeriod:
        if (temporal->versioned == true) return reject("drop SYSTEM VERSIONING before dropping the period");
        if (temporal->periodKnown && !temporal->period)
          return reject("HyperSQL table has no SYSTEM_TIME period");
        if (temporal->period) {
          const auto &period = *temporal->period;
          const auto boundary = [&](std::string_view name) {
            return columnNameEquals(period.start, name) || columnNameEquals(period.end, name);
          };
          table.columns.erase(std::remove_if(table.columns.begin(), table.columns.end(), [&](const auto &column) {
            return boundary(column.name);
          }), table.columns.end());
          if (std::any_of(table.primaryKey.begin(), table.primaryKey.end(), boundary)) {
            table.primaryKeyKnown = false;
            table.primaryKey.clear();
          }
          table.strictUniqueKeys.erase(std::remove_if(table.strictUniqueKeys.begin(), table.strictUniqueKeys.end(),
              [&](const auto &key) { return std::any_of(key.begin(), key.end(), boundary); }), table.strictUniqueKeys.end());
        } else {
          table.complete = table.arityKnown = false;
        }
        temporal->periodKnown = true;
        temporal->period.reset();
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::EnableVersioning:
        if (temporal->versioned == true) return reject("HyperSQL SYSTEM VERSIONING is already enabled");
        if (table.sessionTemporary || (temporal->periodKnown && !temporal->period))
          return reject("HyperSQL SYSTEM VERSIONING requires a SYSTEM_TIME period");
        temporal->versioned = true;
        break;
      case HsqlDbTemporalOperation::DisableVersioning:
        if (temporal->versioned == false) return reject("HyperSQL SYSTEM VERSIONING is not enabled");
        temporal->versioned = false;
        break;
      case HsqlDbTemporalOperation::Define:
        return reject("invalid ALTER TABLE period operation");
      }
      table.hsqlDbTemporal = std::move(temporal);
      return {};
    }
    if (temporal->period) {
      for (const auto &action : ddl.actions) {
        if (!action.name) continue;
        auto &period = *temporal->period;
        const bool isStart = columnNameEquals(*action.name, period.start);
        if (!isStart && !columnNameEquals(*action.name, period.end)) continue;
        if (action.kind == AlterKind::RenameColumn && action.newName) {
          (isStart ? period.start : period.end) = *action.newName;
        } else if (action.kind == AlterKind::DropColumn || action.kind == AlterKind::AlterType ||
                   action.kind == AlterKind::ModifyColumn || action.kind == AlterKind::SetDefault ||
                   action.kind == AlterKind::DropDefault || action.kind == AlterKind::SetNotNull ||
                   action.kind == AlterKind::DropNotNull) {
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "HyperSQL cannot drop or redefine a SYSTEM_TIME boundary column"};
        }
      }
      table.hsqlDbTemporal = std::move(temporal);
    }
  }
  if (ddl.tiDbTtl) return applyTiDbTtl(table, *ddl.tiDbTtl);
  if (ddl.spannerTtl) {
    if (auto error = checkSpannerTtl(table, *ddl.spannerTtl)) return error;
    table.spannerTtlColumn = ddl.spannerTtl->column.value_or(std::string{});
    return {};
  }
  if (ddl.tableComment) table.comment = *ddl.tableComment;
  const bool ndbOptionsOnly = profile.extension == SqlExtension::MySqlNdb && !ddl.engine.empty();
  if (ddl.actions.empty() && (ndbOptionsOnly || ddl.tableComment || !ddl.mysqlAlterDirectives.empty()) && !ddl.partition && !ddl.partitionOperation)
    return {};
  for (const auto &action : ddl.actions) {
    if (action.kind != AlterKind::PostgresSetLogged && action.kind != AlterKind::PostgresSetUnlogged) continue;
    if (table.sessionTemporary || table.postgresForeignServer ||
        (table.kindKnown && table.kind != ObjectKind::Table) ||
        (table.postgresPartitionStrategy && table.postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned))
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                        "SET LOGGED or UNLOGGED requires an ordinary non-temporary table"};
    table.postgresUnlogged = action.kind == AlterKind::PostgresSetUnlogged;
  }
  for (const auto &action : ddl.actions)
    if (action.kind == AlterKind::MySqlSetTablespace && action.name)
      table.mySqlTablespace = action.name;
  if (!ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) {
          return mysqlIndexAlteration(action.kind) || action.kind == AlterKind::MySqlSetCheckEnforcement ||
              action.kind == AlterKind::MySqlSetConstraintEnforcement || action.kind == AlterKind::TableTriggerMode ||
              action.kind == AlterKind::MySqlIndexKeysMode || action.kind == AlterKind::MySqlTableRebuild ||
              action.kind == AlterKind::MySqlSetTablespace ||
              (action.mysqlTableCharacterSet && !action.mysqlTableCharacterSet->convertsColumns) ||
              action.kind == AlterKind::MySqlDropCheck || action.kind == AlterKind::PostgresTriggerMode ||
              action.kind == AlterKind::PostgresRuleMode || action.kind == AlterKind::PostgresReplicaIdentity ||
              action.kind == AlterKind::PostgresClusterIndex ||
              action.kind == AlterKind::PostgresSetAccessMethod || action.kind == AlterKind::PostgresSetTablespace ||
              action.kind == AlterKind::PostgresSetLogged || action.kind == AlterKind::PostgresSetUnlogged ||
              (action.kind == AlterKind::DropConstraint && action.constraint &&
               action.constraint->kind == ConstraintKind::ForeignKey) ||
              action.kind == AlterKind::ValidateConstraint || action.kind == AlterKind::RenameConstraint;
        })) return {};
  // Constraint changes/dependencies need a dedicated key model. Never
  // keep a primary-key exemption after an unmodeled ALTER.
  const bool ydbNonKeyAlter = dialectScriptTraits(dialect).isYdb && std::all_of(ddl.actions.begin(), ddl.actions.end(),
      [](const auto &action) {
        return action.kind == AlterKind::AddColumn || action.kind == AlterKind::DropColumn || mysqlIndexAlteration(action.kind);
      });
  if (!ydbNonKeyAlter) {
    table.primaryKeyKnown = false;
    table.primaryKey.clear();
  }
  table.spannerKeyDescending.reset();
  if (dialectScriptTraits(dialect).isPostgres) {
    const bool onlyAddedConstraints = !ddl.actions.empty() && std::all_of(ddl.actions.begin(), ddl.actions.end(),
        [](const auto &action) { return action.kind == AlterKind::AddConstraint; });
    if (onlyAddedConstraints) {
      if (const auto added = declaredPostgresTemporalKeys(ddl)) {
        auto keys = std::make_shared<std::vector<PostgresTemporalKeyDefinition>>();
        if (table.postgresTemporalKeys) *keys = *table.postgresTemporalKeys;
        keys->insert(keys->end(), added->begin(), added->end());
        table.postgresTemporalKeys = std::move(keys);
      }
    } else {
      table.postgresTemporalKeys.reset();
      table.postgresTemporalKeysComplete = false;
    }
  }
  for(auto &column:table.columns)if(!column.nonNullKnown && column.sqlType && column.sqlType->nullability==Nullability::NotNull) {
    auto type=*column.sqlType;type.nullability=Nullability::Unknown;column.sqlType=std::make_shared<const SqlType>(std::move(type));
  }
  const bool inferRename = !table.complete && canInferAlterColumns(ddl, profile);
  const bool mysqlColumns = hasFeatureGrammar(profile, SqlFeature::MySqlColumnPlacement) &&
      std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) { return mysqlColumnShapeAction(action.kind); });
  if (mysqlColumns)
    if (auto error = applyMySqlColumnChanges(table, ddl, declarationProfile)) return error;
  for (const auto &action : ddl.actions) {
    if (mysqlColumns && mysqlColumnShapeAction(action.kind)) continue;
    // A rollup has its own column list. Never remove or reposition a
    // base column using an index-local ordinal.
    if (action.dorisChange && action.dorisChange->rollup) {
      if (action.kind == AlterKind::AddColumn || action.kind == AlterKind::ModifyColumn)
        table.complete = table.arityKnown = false;
      continue;
    }
    if (action.kind == AlterKind::DorisColumnOrder && action.dorisChange) {
      // The order list describes the full base index, not sort expressions.
      if (!table.complete || !table.arityKnown) continue;
      const auto &order = action.dorisChange->order;
      if (order.size() != table.columns.size())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                          "Doris ALTER TABLE ORDER BY must include all columns"};
      std::unordered_map<std::string, std::size_t> positions;
      for (std::size_t i = 0; i < table.columns.size(); ++i)
        positions.emplace(asciiUpper(table.columns[i].name), i);
      std::vector<std::size_t> ordinals;
      ordinals.reserve(order.size());
      for (const auto &field : order) {
        const auto found = positions.find(asciiUpper(field));
        if (found == positions.end())
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "unknown or repeated Doris ORDER BY column: " + field};
        ordinals.push_back(found->second);
        positions.erase(found);
      }
      std::vector<ColumnDefinition> reordered;
      reordered.reserve(order.size());
      for (const auto ordinal : ordinals) reordered.push_back(std::move(table.columns[ordinal]));
      table.columns = std::move(reordered);
      continue;
    }
    if (mysqlIndexAlteration(action.kind)) continue;
    const auto *name = action.name ? &*action.name : nullptr;
    if (!name && (dialectPrinterTraits(dialect).isMySqlFamilyEngine || dialectScriptTraits(dialect).isOracle) &&
        action.kind == AlterKind::ModifyColumn && action.column)
      name = &action.column->name;
    auto column = std::find_if(
        table.columns.begin(), table.columns.end(), [&](const auto &col) {
          return name && columnNameEquals(col.name, *name);
        });
    if (column != table.columns.end() && column->edbSystemRowId &&
        (action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn ||
         action.kind == AlterKind::AlterType)) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "EDB system ROWID cannot be dropped, renamed or retyped"};
    }
    const bool h2NeedsColumn = dialectScriptTraits(dialect).isH2 && (action.kind == AlterKind::AlterType ||
        action.kind == AlterKind::SetNotNull || action.kind == AlterKind::DropNotNull ||
        action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault ||
        action.kind == AlterKind::DropGenerationExpression);
    const bool damengNeedsColumn = profile.extension == SqlExtension::Dameng &&
        (action.kind == AlterKind::SetNotNull || action.kind == AlterKind::DropNotNull ||
         action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault);
    if ((h2NeedsColumn || damengNeedsColumn) && column == table.columns.end() && table.complete) {
      if (action.ifExists) continue;
      return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "ALTER column does not exist in this script context"};
    }
    const bool altersTtlField = dialectScriptTraits(dialect).isTiDb && name &&
        table.tiDbTtlColumn && !table.tiDbTtlColumn->empty() && columnNameEquals(*table.tiDbTtlColumn, *name);
    if (altersTtlField && action.kind == AlterKind::DropColumn)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "remove TTL before dropping its column"};
    if (auto error = checkSpannerTtlColumnChange(table, action, dialect)) return error;
    if (action.kind == AlterKind::PostgresForeignOptions) {
      if (action.name && column == table.columns.end() && table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "foreign table column not found in this script context"};
      continue;
    }
    if (action.kind == AlterKind::AddColumn && action.column) {
      const auto exists = std::any_of(
          table.columns.begin(), table.columns.end(), [&](const auto &col) {
            return columnNameEquals(col.name, action.column->name);
          });
      if (exists && !action.ifNotExists)
        return Diagnostic{
            DiagnosticCode::InvalidQueryShape, action.origin,
            "column is already declared in this script context"};
      if (exists) continue;
      if (action.ifNotExists && !table.complete) {
        // The name exists on either path, its declaration need not match.
        table.columns.push_back({action.column->name});
      } else table.columns.push_back(declaredColumn(*action.column, declarationProfile));
    } else if (action.kind == AlterKind::DropColumn) {
      if (column == table.columns.end() && table.complete && !action.ifExists)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
      if (column != table.columns.end()) {
        if (std::find(table.netezzaDistribution.begin(), table.netezzaDistribution.end(), column->name) !=
            table.netezzaDistribution.end())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "Netezza cannot drop a column used as a distribution key"};
        table.columns.erase(column);
      }
    } else if (action.kind == AlterKind::DropConstraint && action.constraint &&
               action.constraint->kind == ConstraintKind::Unique && table.complete) {
      for (const auto &keyColumn : action.constraint->columns) {
        if (std::none_of(table.columns.begin(), table.columns.end(), [&](const auto &member) {
              return columnNameEquals(member.name, keyColumn);
            }))
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "DROP UNIQUE references a column not found in this script context: " + keyColumn};
      }
    } else if (action.kind == AlterKind::RenameColumn && action.newName) {
      if (column == table.columns.end() && table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
      if (std::any_of(table.columns.begin(), table.columns.end(),
                      [&](const auto &other) {
                        return (column == table.columns.end() ||
                                &other != &*column) &&
                               columnNameEquals(other.name, *action.newName);
                      }))
        return Diagnostic{
            DiagnosticCode::InvalidQueryShape, action.origin,
            "renamed column already exists in this script context"};
      if (column != table.columns.end()) {
        std::replace(table.netezzaDistribution.begin(), table.netezzaDistribution.end(), column->name, *action.newName);
        column->name = *action.newName;
      } else if (inferRename && !action.ifExists) {
        table.columns.push_back({*action.newName});
      }
      if (altersTtlField) table.tiDbTtlColumn = *action.newName;
    } else if (action.kind == AlterKind::SetColumnVisibility && action.columnVisibility) {
      if (column != table.columns.end()) column->hidden = !action.columnVisibility->visible;
      else if (table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                          "ALTER column not found in this script context"};
    } else if (action.kind == AlterKind::AlterType && action.type) {
      if (column != table.columns.end()) {
        column->type = action.type->arrayDimensions ? ValueType::Unknown : typeCategory(action.type->name,dialect);
        const bool nativeType = profile.extension == SqlExtension::EdbAdvancedServer ||
                                profile.extension == SqlExtension::Dameng || dialectScriptTraits(dialect).isH2;
        auto type = resolveDeclaredType(*action.type, nativeType ? profile : DialectProfile{dialect}).type;
        if (nativeType) column->type = valueCategory(type);
        if(column->sqlType)type.nullability=column->sqlType->nullability;
        column->sqlType=std::make_shared<const SqlType>(std::move(type));
      }
    } else if ((action.kind == AlterKind::ModifyColumn ||
                action.kind == AlterKind::ChangeColumn) &&
               action.column) {
      if (column != table.columns.end()) {
        if (dialectScriptTraits(dialect).isOracle) {
          const auto &definition = *action.column;
          const bool wasHidden = column->hidden;
          if (!definition.type.name.empty()) {
            auto replacement = declaredColumn(definition, declarationProfile);
            if (!definition.nullable) replacement.nonNullKnown = column->nonNullKnown;
            *column = std::move(replacement);
          } else if (definition.nullable) {
            auto type = column->sqlType ? *column->sqlType : categoryType(column->type);
            type.nullability = *definition.nullable ? Nullability::Nullable : Nullability::NotNull;
            column->sqlType = std::make_shared<const SqlType>(std::move(type));
            column->nonNullKnown = !*definition.nullable;
          }
          column->hidden = definition.visibility ? !definition.visibility->visible : wasHidden;
          if (wasHidden && !column->hidden)
            std::rotate(column, std::next(column), table.columns.end());
        } else {
          *column = declaredColumn(*action.column, declarationProfile);
        }
        if (altersTtlField) {
          if (!possibleTiDbTtlColumn(column->type, column->sqlType.get()))
            return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                              "the TTL column must retain a DATE, DATETIME or TIMESTAMP type"};
          table.tiDbTtlColumn = column->name;
        }
      } else if ((dialectPrinterTraits(dialect).isMySqlFamilyEngine || dialectScriptTraits(dialect).isOracle) && name) {
        if (table.complete)
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "ALTER column not found in this script context"};
        table.columns.push_back(declaredColumn(*action.column, declarationProfile));
      } else {
        table.complete = false;
      }
    } else if (dialectScriptTraits(dialect).isPostgres &&
               (action.kind == AlterKind::SetGenerationExpression || action.kind == AlterKind::DropGenerationExpression ||
                action.kind == AlterKind::SetDefault || action.kind == AlterKind::DropDefault)) {
      if (column == table.columns.end()) {
        if (table.complete)
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin,
                            "ALTER column not found in this script context"};
        continue;
      }
      auto &storage = column->postgresGenerated;
      using Storage = PostgresGeneratedStorage;
      const auto reject = [&](std::string message) {
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, std::move(message)};
      };
      if (action.kind == AlterKind::SetGenerationExpression) {
        if (storage == Storage::Ordinary)
          return reject("SET EXPRESSION requires a generated column");
      } else if (action.kind == AlterKind::DropGenerationExpression) {
        if (storage == Storage::Virtual)
          return reject("DROP EXPRESSION requires a stored generated column");
        if (storage == Storage::Ordinary && !action.ifExists)
          return reject("DROP EXPRESSION requires a generated column");
        storage = Storage::Ordinary;
      } else if (postgresGeneratedColumn(storage)) {
        return reject("generated columns do not have an independent DEFAULT");
      }
    } else if (dialectScriptTraits(dialect).isH2 && action.kind == AlterKind::DropGenerationExpression && column != table.columns.end()) {
      column->writable = true;
    } else if(action.kind==AlterKind::SetNotNull || action.kind==AlterKind::DropNotNull) {
      if(column!=table.columns.end()) {
        auto type=column->sqlType?*column->sqlType:categoryType(column->type);
        type.nullability=action.kind==AlterKind::SetNotNull?Nullability::NotNull:Nullability::Nullable;
        column->nonNullKnown=action.kind==AlterKind::SetNotNull;
        column->sqlType=std::make_shared<const SqlType>(std::move(type));
      }
    } else if (action.kind == AlterKind::EnableRowSecurity ||
               action.kind == AlterKind::DisableRowSecurity) {
      table.rowSecurityDisabledKnown = action.kind == AlterKind::DisableRowSecurity;
    } else if (action.kind == AlterKind::RenameTable && action.newName) {
      table.name = *action.newName;
    }
    if (const auto &change = action.dorisChange; change && action.column && (change->first || change->after)) {
      // ADD can reallocate the column vector. Resolve both iterators against
      // the current definition so AFTER can refer to an earlier ADD.
      auto from = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &item) {
        return columnNameEquals(item.name, action.column->name);
      });
      if (from == table.columns.end()) continue;
      auto to = table.columns.begin();
      if (change->after) {
        to = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &item) {
          return columnNameEquals(item.name, *change->after);
        });
        if (to == table.columns.end()) {
          if (table.complete)
            return Diagnostic{DiagnosticCode::UnknownColumn, change->origin, "Doris AFTER column does not exist"};
          continue;
        }
        ++to;
      }
      if (to < from) std::rotate(to, from, std::next(from));
      else if (to > std::next(from)) std::rotate(from, std::next(from), to);
    }
  }
  if (dialectScriptTraits(dialect).isMySql && profile.extension == SqlExtension::None) {
    const auto conversion = std::find_if(ddl.actions.rbegin(), ddl.actions.rend(), [](const auto &action) {
      return action.mysqlTableCharacterSet && action.mysqlTableCharacterSet->convertsColumns;
    });
    if (conversion != ddl.actions.rend()) {
      const auto &change = *conversion->mysqlTableCharacterSet;
      for (auto &column : table.columns) {
        if (!column.sqlType || column.type != ValueType::String) continue;
        const auto family = column.sqlType->family;
        if (family != TypeFamily::String && family != TypeFamily::Character && family != TypeFamily::VarCharacter) continue;
        const bool binary = change.characterSet && asciiUpper(*change.characterSet) == "BINARY";
        column.type = binary ? ValueType::Binary : ValueType::String;
        auto type = categoryType(column.type);
        type.nullability = column.sqlType->nullability;
        if (change.characterSet && !binary) type.characterSet.push_back(*change.characterSet);
        if (change.collation && !binary) type.collation.push_back(*change.collation);
        column.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
    }
  }
  if ((dialectScriptTraits(dialect).isOracle || dialectScriptTraits(dialect).isMySql || dialectScriptTraits(dialect).isMariaDb) &&
      table.complete && !ddl.actions.empty() &&
      !table.columns.empty() && std::all_of(table.columns.begin(), table.columns.end(),
                                          [](const auto &column) { return column.hidden; }))
    return Diagnostic{DiagnosticCode::InvalidQueryShape, ddl.actions.back().origin,
                      "a table must have a visible column"};
  return {};
}

namespace script_context_detail {
struct CnosDbDatabaseLookup {
  bool dropped = false;
  std::shared_ptr<const std::vector<CnosDbDatabaseOption>> options;
};
struct SqlServerPartitionLookup {
  bool found = false;
  bool dropped = false;
  std::shared_ptr<const SqlType> parameterType;
};
struct CreateTableHost {
  Dialect dialect;
  std::function<std::optional<TableDefinition>(const NameResolutionContext &, const std::vector<std::string> &)> findTable;
  std::function<bool(const NameResolutionContext &, const std::vector<std::string> &)> tableLookupComplete;
  std::function<bool(std::string_view, std::string_view)> columnNameEquals;
  std::function<bool(const NameResolutionContext &, const std::string &)> droppedPostgresForeignServer;
  std::function<std::optional<Diagnostic>(const ModelStatement &, const Key &, const TableDefinition *, const TableDefinition *)> checkSpannerViewDependencies;
  std::function<std::uint64_t()> nextPostgresTableIdentity;
  std::function<std::optional<Diagnostic>(TableDefinition &, const BasicPgInheritance<std::vector<std::string>> &, const NameResolutionContext &)> mergePostgresInheritedColumns;
  std::function<CnosDbDatabaseLookup(const NameResolutionContext &, const std::string &)> findCnosDbDatabase;
  std::function<SqlServerPartitionLookup(const std::string &, const std::string &)> findSqlServerPartitionInfo;
};
std::optional<Diagnostic> populateCreatedTableDefinition(
    TableDefinition &table, const ModelProgram &program, const ModelStatement &q,
    const ModelDdl &ddl, const Key &key, bool nativeOracleView, bool onPrebuilt,
    const std::shared_ptr<const BasicOracleView<std::string>> &oracleView,
    const CreateTableHost &host);
} // namespace script_context_detail

namespace script_context_detail {
std::optional<Diagnostic> populateCreatedTableDefinition(
    TableDefinition &table, const ModelProgram &program, const ModelStatement &q,
    const ModelDdl &ddl, const Key &key, bool nativeOracleView, bool onPrebuilt,
    const std::shared_ptr<const BasicOracleView<std::string>> &oracleView,
    const CreateTableHost &host) {
    if (const auto *lock = ddl.getExt<SapAseTableLock>()) table.sapAseLockScheme = lock->scheme;
    if (dialectScriptTraits(host.dialect).isTdengine && ddl.tdengineSuperTable) {
      table.tdengineTagNames.emplace();
      for (const auto &tag : ddl.tdengineTags) table.tdengineTagNames->push_back(tag.name);
    }
    if (dialectScriptTraits(host.dialect).isQuestDb && ddl.object == ObjectKind::Table)
      table.questDbTimestamp = ddl.questDbTable ? ddl.questDbTable->timestamp.value_or("") : std::string{};
    std::unique_ptr<TableDefinition> mysqlSelect;
    if (q.source && ddl.object == ObjectKind::Table && !ddl.definitions.empty() &&
        dialectScriptTraits(program.sourceDialect).isMySql &&
        hasFeatureGrammar(program.sourceProfile(q), SqlFeature::MySqlGeneratedColumns)) {
      mysqlSelect = std::make_unique<TableDefinition>();
      mysqlSelect->columns = std::move(table.columns);
      mysqlSelect->complete = table.complete;
      mysqlSelect->arityKnown = table.arityKnown;
    }
    if (!ddl.definitions.empty()) {
      table.columns.clear();
      table.complete = table.arityKnown = true;
      if (program.sourceExtension == SqlExtension::Dameng && ddl.object == ObjectKind::Table)
        table.damengGeneratedColumn.emplace();
      for (const auto &col : ddl.definitions) {
        if (program.sourceExtension == SqlExtension::Vastbase || dialectScriptTraits(program.sourceProfile(q)).isFireboltFamily ||
            program.sourceExtension == SqlExtension::CrateDb || program.sourceExtension == SqlExtension::AlloyDb ||
            dialectScriptTraits(program.sourceProfile(q)).isTimesTenFamily || program.sourceExtension == SqlExtension::Athena ||
            program.sourceExtension == SqlExtension::SapAse || program.sourceExtension == SqlExtension::Yellowbrick ||
            program.sourceExtension == SqlExtension::Babelfish || program.sourceExtension == SqlExtension::SapIq ||
            program.sourceExtension == SqlExtension::AuroraDsql || program.sourceExtension == SqlExtension::MariaDbOracle ||
            program.sourceExtension == SqlExtension::EdbAdvancedServer || program.sourceExtension == SqlExtension::SpannerPostgres ||
            program.sourceExtension == SqlExtension::MySqlNdb || program.sourceExtension == SqlExtension::Redshift ||
            isDorisGrammar(program.sourceExtension) ||
            program.sourceExtension == SqlExtension::Dameng || isDb2ForI(program.sourceExtension) || dialectScriptTraits(host.dialect).isH2)
          table.columns.push_back(declaredColumn(col, program.sourceProfile(q)));
        else table.columns.push_back(declaredColumn(col, host.dialect));
        if (program.sourceExtension == SqlExtension::IvorySql) {
          if (auto native = resolveIvorySqlType(col.type, q.context.ivorySqlMode, TypeUse::Declaration)) {
            if (!native->error.empty())
              return Diagnostic{DiagnosticCode::InvalidQueryShape, col.type.origin, native->error};
            auto &column = table.columns.back();
            native->type.nullability = column.nonNullKnown ? Nullability::NotNull : Nullability::Unknown;
            column.type = valueCategory(native->type);
            column.sqlType = std::make_shared<const SqlType>(std::move(native->type));
          }
        }
        if (table.damengGeneratedColumn && col.identity != IdentityKind::None) {
          *table.damengGeneratedColumn = {col.name, col.identity};
          table.columns.back().nonNullKnown = true;
        }
      }
      if (mysqlSelect) {
        const auto origin = program.queries.at(q.source - 1).origin;
        if (auto error = appendMySqlSelectColumns(table, *mysqlSelect, origin)) return error;
      }
      if (program.sourceExtension == SqlExtension::ManticoreSearch &&
          std::none_of(table.columns.begin(), table.columns.end(), [](const auto &column) {
            return asciiUpper(column.name) == "ID";
          })) {
        BasicColumnSpec<std::string, std::vector<std::string>> idColumn;
        idColumn.name = "id";
        idColumn.type.name = {"BIGINT"};
        idColumn.nullable = false;
        table.columns.insert(table.columns.begin(), declaredColumn(idColumn, host.dialect));
      }
      if (ddl.transwarpLayout)
        for (const auto &partition : ddl.transwarpLayout->partitionColumns)
          table.columns.push_back(declaredColumn(partition, host.dialect));
      if (ddl.tdengineSuperTable)
        for (const auto &tag : ddl.tdengineTags) table.columns.push_back(declaredColumn(tag, host.dialect));
      if (ddl.kwDbTimeSeriesTable)
        for (const auto &tag : ddl.kwDbTimeSeriesTable->tags) table.columns.push_back(declaredColumn(tag, host.dialect));
    } else if (q.source && ddl.object == ObjectKind::Table &&
               (usesPartialCtasNames(program.sourceExtension) || ddl.teradataCtas)) {
      if (!q.tables.empty() && q.tables.front().definition)
        table = *q.tables.front().definition;
    } else if (q.source && q.kind == StatementKind::Create &&
               (ddl.object == ObjectKind::View || ddl.object == ObjectKind::MaterializedView) &&
               dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile) {
      // CREATE OR REPLACE resolves in the creation namespace. An unqualified
      // lookup could otherwise pick a view later in search_path or a temp view.
      std::optional<TableDefinition> existing;
      if (ddl.orReplace) {
        if (ddl.name.size() == 1 && !key.schema.empty())
          existing = host.findTable(q.context, {key.schema, ddl.name.front()});
        else
          existing = host.findTable(q.context, ddl.name);
      }
      const auto *priorView = existing && ddl.temporary == existing->sessionTemporary ? &*existing : nullptr;
      if (auto error = postgresViewColumns(q, program.queries.at(q.source - 1), table, priorView)) return error;
    } else if (!ddl.columns.empty()) {
      std::vector<ColumnDefinition> columns;
      for (std::size_t i = 0; i < ddl.columns.size(); ++i) {
        columns.push_back({ddl.columns[i], i < table.columns.size()?table.columns[i].type:ValueType::Unknown,
                           i<table.columns.size()?table.columns[i].sqlType:std::shared_ptr<const SqlType>{}});
        if (dialectScriptTraits(program.sourceDialect).isMySql && ddl.object == ObjectKind::View &&
            table.arityKnown && table.columns.size() == ddl.columns.size())
          columns.back().mysqlGenerated = table.columns[i].mysqlGenerated;
      }
      table.columns = std::move(columns);
      table.complete = table.arityKnown = true;
    }
    if (ddl.trino && !ddl.trino->likes.empty()) {
      std::vector<ColumnDefinition> expanded;
      std::unordered_set<std::string> columnNames;
      std::size_t totalBytes = 0;
      const auto add = [&](ColumnDefinition column, SourceRange origin) -> std::optional<Diagnostic> {
        totalBytes += sizeof(ColumnDefinition) + column.name.size();
        if (totalBytes > 8 * 1024 * 1024)
          return Diagnostic{DiagnosticCode::ResourceLimit, origin, "Trino LIKE columns exceed the script context limit"};
        if (!columnNames.insert(fold(column.name)).second)
          return Diagnostic{DiagnosticCode::DuplicateAlias, origin, "duplicate Trino column: " + column.name};
        expanded.push_back(std::move(column));
        return {};
      };
      table.complete = table.arityKnown = true;
      std::size_t nextLike = 0;
      for (std::size_t i = 0; i <= table.columns.size(); ++i) {
        while (nextLike < ddl.trino->likes.size() && ddl.trino->likes[nextLike].beforeColumn == i) {
          const auto &like = ddl.trino->likes[nextLike++];
          const auto existing = host.findTable(q.context, like.table);
          if (!existing && host.tableLookupComplete(q.context, like.table))
            return Diagnostic{DiagnosticCode::UnknownTable, like.origin, "table used by Trino LIKE does not exist"};
          table.complete &= existing && existing->complete;
          table.arityKnown &= existing && existing->arityKnown;
          if (existing)
            for (const auto &column : existing->columns)
              if (auto diagnostic = add(column, like.origin)) return diagnostic;
        }
        if (i < table.columns.size())
          if (auto diagnostic = add(std::move(table.columns[i]), ddl.definitions[i].origin)) return diagnostic;
      }
      table.columns = std::move(expanded);
    }
    if (nativeOracleView && ddl.orReplace) {
      const auto existing = host.findTable(q.context, ddl.name);
      if (existing && existing->kindKnown && existing->kind != ObjectKind::View)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle view replacement targets a different object kind"};
      if (existing && existing->oracleEditioningView &&
          *existing->oracleEditioningView != (oracleView && oracleView->editioning))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "Oracle cannot replace a view with a different editioning kind"};
    }
    if (nativeOracleView) {
      rememberOracleViewConstraints(table, ddl);
      table.oracleEditioningView = oracleView && oracleView->editioning;
      table.oracleViewReadOnly = oracleView && oracleView->restriction == OracleViewRestriction::ReadOnly;
      if (oracleView) {
        for (const auto &[index, visibility] : oracleView->visibility)
          if (index < table.columns.size()) table.columns[index].hidden = !visibility.visible;
      }
      if (oracleView && !oracleView->deferredDiagnostics.empty()) table.complete = table.arityKnown = false;
    }
    if (onPrebuilt) {
      const auto container = host.findTable(q.context, ddl.name);
      if (!container && host.tableLookupComplete(q.context, ddl.name))
        return Diagnostic{DiagnosticCode::UnknownTable, q.origin, "ON PREBUILT TABLE requires an existing container table"};
      if (container && container->kind != ObjectKind::Table)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "ON PREBUILT TABLE requires a table, not a view"};
      if (container && container->complete && table.complete) {
        std::set<std::string_view> containerColumns;
        for (const auto &column : container->columns) containerColumns.insert(column.name);
        for (const auto &column : table.columns) {
          if (!containerColumns.count(column.name))
            return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                              "Oracle materialized view column is absent from its prebuilt table: " + column.name};
        }
      }
      if (container) table = *container;
    }
    if(q.source && ddl.object==ObjectKind::Table && ddl.definitions.empty() &&
       program.sourceExtension != SqlExtension::FabricWarehouse)for(auto &column:table.columns) {
      // CREATE TABLE ... SELECT materializes values, not source generation
      // rules. CREATE TABLE ... LIKE above deliberately preserves them.
      column.mysqlGenerated = MySqlGeneratedStorage::Ordinary;
      column.mysqlAutoIncrement = false;
      column.nonNullKnown=false;
      if(column.sqlType){auto type=*column.sqlType;type.nullability=Nullability::Unknown;column.sqlType=std::make_shared<const SqlType>(std::move(type));}
    }
    table.database = key.database;
    table.schema = key.schema;
    table.name = ddl.name.back();
    table.kind = ddl.object;
    if (dialectScriptTraits(host.dialect).isCnosDb && table.kind == ObjectKind::Table && !key.database.empty()) {
      const auto database = host.findCnosDbDatabase(q.context, key.database);
      if (database.dropped)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin, "CnosDB table belongs to a dropped database"};
      if (database.options)
        for (const auto &option : *database.options) {
          const auto *precision = std::get_if<CnosDbPrecision>(&option.value);
          if (!precision) continue;
          for (auto &column : table.columns)
            if (column.cnosDbRole == CnosDbColumnRole::Time && column.sqlType) {
              auto type = *column.sqlType;
              type.precision = static_cast<int>(*precision);
              column.sqlType = std::make_shared<const SqlType>(std::move(type));
            }
        }
    }
    if (q.ext().spannerViewReferences) {
      table.spannerViewReferences = q.ext().spannerViewReferences;
      const auto priorView = ddl.orReplace ? host.findTable(q.context, ddl.name) : std::optional<TableDefinition>{};
      if (const auto error = host.checkSpannerViewDependencies(q, key, priorView ? &*priorView : nullptr, &table))
        return error;
    }
    if (dialectScriptTraits(host.dialect).isDb2 && program.sourceExtension == SqlExtension::None &&
        ddl.object == ObjectKind::Table) {
      table.db2BusinessPeriodKnown = true;
      table.db2BusinessPeriod = ddl.db2BusinessPeriod;
    }
    if (dialectScriptTraits(host.dialect).isHsqlDb && table.kind == ObjectKind::Table) {
      auto temporal = std::make_shared<HsqlDbTemporalCatalog>();
      temporal->periodKnown = true;
      if (ddl.hsqlDbTemporal) temporal->period = ddl.hsqlDbTemporal->period;
      temporal->versioned = ddl.hsqlDbTemporal && ddl.hsqlDbTemporal->versioned;
      table.hsqlDbTemporal = std::move(temporal);
    }
    if (program.sourceExtension == SqlExtension::Athena && table.kind == ObjectKind::Table)
      table.athenaLayout = athenaCatalogLayout(q);
    table.sessionTemporary = dialectScriptTraits(host.dialect).isSqlAnywhere ? key.localTemporary : ddl.temporary;
    if (dialectScriptTraits(host.dialect).isSqlServer && key.database == "tempdb" && key.schema == "dbo" &&
        !key.name.empty() && key.name.front() == '#' && ddl.object == ObjectKind::Table)
      table.sessionTemporary = true;
    if (dialectScriptTraits(host.dialect).isTeradata && ddl.globalTemporary) table.sessionTemporary = false;
    if (dialectScriptTraits(host.dialect).isSnowflake) {
      table.snowflakeDynamicTable.reset();
      if (const auto &dynamic = ddl.snowflakeDynamicTable) {
        auto catalog = std::make_shared<SnowflakeDynamicTableCatalog>();
        catalog->lag = dynamic->lag;
        catalog->warehouse = dynamic->warehouse;
        catalog->schedulerEnabled = dynamic->schedulerEnabled.value_or(true);
        catalog->transient = dynamic->transient;
        table.snowflakeDynamicTable = std::move(catalog);
        for (auto &column : table.columns) column.writable = false;
      }
    }
    if (ddl.fabricWarehouseTable) {
      auto native = std::make_shared<FabricWarehouseTableCatalog>();
      native->layout = *ddl.fabricWarehouseTable;
      native->keysComplete = true;
      for (std::size_t i = 0; i < ddl.definitions.size(); ++i) {
        const auto &definition = ddl.definitions[i];
        const bool identity = definition.identity != IdentityKind::None;
        if (identity) native->identity = definition.name;
        auto &column = table.columns[i];
        column.nonNullKnown = identity || definition.nullable == false;
        if (column.sqlType) {
          auto type = *column.sqlType;
          type.nullability = column.nonNullKnown ? Nullability::NotNull : Nullability::Nullable;
          column.sqlType = std::make_shared<const SqlType>(std::move(type));
        }
      }
      table.fabricWarehouse = std::move(native);
    }
    table.sqlAnywhereTemporaryTable = ddl.sqlAnywhereTemporaryTable;
    if (ddl.voltDbTable) {
      auto descriptor = std::make_shared<VoltDbCatalog>();
      descriptor->stream = ddl.voltDbTable->stream;
      descriptor->partition = ddl.voltDbTable->partition;
      descriptor->ttlPresent = ddl.voltDbTable->ttl.has_value();
      const auto addKeys = [&](const auto &constraints, const std::string *column) {
        for (const auto &constraint : constraints) {
          if (constraint.kind != ConstraintKind::Unique && constraint.kind != ConstraintKind::PrimaryKey) continue;
          auto &key = descriptor->keys.emplace_back();
          key.assumed = constraint.voltAssumeUnique;
          key.columns = column ? std::vector<std::string>{*column} : constraint.columns;
        }
      };
      for (const auto &column : ddl.definitions) addKeys(column.constraints, &column.name);
      addKeys(ddl.constraints, nullptr);
      table.voltDb = std::move(descriptor);
    }
    if (const auto *nt = ddl.getExt<NetezzaTableOptions>()) {
      if (ddl.mppLayout) table.netezzaDistribution = ddl.mppLayout->distributionColumns;
      table.netezzaRetentionDays = ddl.temporary ? std::optional<std::uint64_t>{0} : nt->retentionDays;
    }
    if (ddl.ksqlSource) {
      table.ksqlSource = static_cast<const KsqlSourceCatalog &>(*ddl.ksqlSource);
      table.ksqlSource->derived = q.source != 0;
      if (!q.source && ddl.definitions.empty()) table.complete = table.arityKnown = false;
      const auto addMetadataColumn = [&](const char *name, int bits) {
        SqlType type;
        type.family = TypeFamily::Integer;
        type.bits = bits;
        type.nullability = Nullability::NotNull;
        type.unsignedInteger = false;
        table.columns.push_back({name, ValueType::Integer,
            std::make_shared<const SqlType>(std::move(type)), true, true});
        table.columns.back().writable = false;
      };
      addMetadataColumn("ROWTIME", 64);
      addMetadataColumn("ROWPARTITION", 32);
      addMetadataColumn("ROWOFFSET", 64);
      for (std::size_t index = 0; index < ddl.definitions.size(); ++index) {
        const auto &column = ddl.definitions[index];
        if (column.ksqlColumn && (column.ksqlColumn->role == KsqlColumnRole::Header ||
                                  column.ksqlColumn->role == KsqlColumnRole::Headers))
          table.columns[index].writable = false;
      }
    }
    if (dialectPrinterTraits(program.sourceProfile(q)).isExactMySqlProfile &&
        ddl.object == ObjectKind::Table && !ddl.tablespace.empty())
      table.mySqlTablespace = ddl.tablespace;
    if (ddl.olap && ddl.olap->view)
      for (const auto &comment : ddl.olap->view->columnComments)
        if (comment.index < table.columns.size()) table.columns[comment.index].comment = comment.text;
    if (ddl.tableComment) table.comment = *ddl.tableComment;
    if (dialectScriptTraits(host.dialect).isPostgres && ddl.object == ObjectKind::MaterializedView)
      table.postgresMaterializedViewPopulated = !ddl.withNoData;
    if (dialectScriptTraits(host.dialect).isOracle && ddl.object == ObjectKind::Table) {
      table.oraclePartitionMethod = OraclePartitionMethod::Unpartitioned;
      table.oracleSubpartitionMethod = OraclePartitionMethod::Unpartitioned;
      if (ddl.oraclePartition) {
        const auto &partition = *ddl.oraclePartition;
        table.oraclePartitionMethod = partition.key.method;
        table.oraclePartitionArity = partition.key.columns.size();
        table.oracleRangeHasUnboundedEnd = partition.key.method == OraclePartitionMethod::Range &&
            !partition.partitions.empty() && oracleUnboundedRangeEnd(partition.partitions.back());
        if (partition.subpartitionKey) {
          table.oracleSubpartitionMethod = partition.subpartitionKey->method;
          table.oracleSubpartitionArity = partition.subpartitionKey->columns.size();
        }
      }
    }
    if (dialectScriptTraits(host.dialect).isTiDb && ddl.object == ObjectKind::Table) {
      if (ddl.likeTable.empty()) table.tiDbTtlColumn = std::string{};
      if (ddl.tiDbTtl)
        if (auto error = applyTiDbTtl(table, *ddl.tiDbTtl)) return error;
    }
    if ((program.sourceExtension == SqlExtension::SpannerPostgres || program.sourceExtension == SqlExtension::Spanner) &&
        ddl.object == ObjectKind::Table) {
      table.spannerTtlColumn = std::string{};
      if (ddl.spannerTtl && ddl.spannerTtl->column) table.spannerTtlColumn = *ddl.spannerTtl->column;
      if (program.sourceExtension == SqlExtension::SpannerPostgres)
        updateSpannerGeneratedDependencies(table, q);
    }
    if (ddl.postgresForeignTable) {
      const auto &foreign = *ddl.postgresForeignTable;
      if (!foreign.server || host.droppedPostgresForeignServer(q.context, *foreign.server))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, q.origin,
                          "foreign table requires a server that has not been dropped or renamed"};
      table.postgresForeignServer = foreign.server;
      table.rowSecurityDisabledKnown = false;
      if (!foreign.parents.empty()) {
        TableDefinition inheritedColumns;
        std::unordered_map<std::string, std::size_t> positions;
        for (const auto &parent : foreign.parents) {
          const auto declaration = host.findTable(q.context, parent);
          if (!declaration) {
            inheritedColumns.complete = inheritedColumns.arityKnown = false;
            continue;
          }
          inheritedColumns.complete &= declaration->complete;
          inheritedColumns.arityKnown &= declaration->arityKnown;
          for (const auto &column : declaration->columns) {
            const auto [position, added] = positions.emplace(column.name, inheritedColumns.columns.size());
            if (added) {
              if (inheritedColumns.columns.size() >= 8192)
                return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "foreign table inheritance exceeds the column budget"};
              inheritedColumns.columns.push_back(column);
            } else {
              auto &existing = inheritedColumns.columns[position->second];
              existing.nonNullKnown |= column.nonNullKnown;
              if (existing.type != column.type) {
                existing.type = ValueType::Unknown;
                existing.sqlType.reset();
              }
            }
          }
        }
        for (auto &column : table.columns) {
          const auto [position, added] = positions.emplace(column.name, inheritedColumns.columns.size());
          if (added) {
            if (inheritedColumns.columns.size() >= 8192)
              return Diagnostic{DiagnosticCode::ResourceLimit, q.origin, "foreign table inheritance exceeds the column budget"};
            inheritedColumns.columns.push_back(std::move(column));
          } else {
            auto &existing = inheritedColumns.columns[position->second];
            column.nonNullKnown |= existing.nonNullKnown;
            existing = std::move(column);
          }
        }
        table.columns = std::move(inheritedColumns.columns);
        table.complete = inheritedColumns.complete;
        table.arityKnown = inheritedColumns.arityKnown;
      }
    }
    if (dialectScriptTraits(host.dialect).isMonetDb && ddl.object == ObjectKind::Table) {
      table.monetDbTableKind = ddl.monetDbTable ? ddl.monetDbTable->kind : MonetDbTableKind::Regular;
      if (table.monetDbTableKind == MonetDbTableKind::Regular)
        table.monetDbAccessMode = MonetDbAccessMode::ReadWrite;
      table.monetDbPartitionStrategy = ddl.monetDbTable ? ddl.monetDbTable->strategy : MonetDbPartitionStrategy::None;
    }
    if (dialectScriptTraits(host.dialect).isYdb && ddl.object == ObjectKind::Table)
      declareYdbIndexes(table, ddl);
    if (dialectScriptTraits(host.dialect).isOracle && ddl.object == ObjectKind::Table &&
        (program.sourceExtension == SqlExtension::None || program.sourceExtension == SqlExtension::Dameng))
      rememberOracleTableConstraints(table, ddl);
    if (dialectPrinterTraits(program.sourceProfile(q)).isExactPostgresProfile && ddl.object == ObjectKind::Table)
      table.postgresTableIdentity = host.nextPostgresTableIdentity();
    if (ddl.postgresInheritance)
      if (auto error = host.mergePostgresInheritedColumns(table, *ddl.postgresInheritance, q.context)) return error;
    table.noDescendantsKnown = dialectScriptTraits(host.dialect).isPostgres && ddl.object == ObjectKind::Table &&
        !ddl.postgresPartition && !ddl.postgresForeignTable;
    if (dialectPrinterTraits(program.sourceProfile(q)).isExactSqlServerProfile && ddl.object == ObjectKind::Table) {
      table.sqlServerPartitionScheme = std::string{};
      if (const auto &placement = ddl.sqlServerTablePlacement; placement && placement->partitionColumn) {
        const auto column = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &def) {
          return host.columnNameEquals(def.name, *placement->partitionColumn);
        });
        if (table.complete && column == table.columns.end())
          return Diagnostic{DiagnosticCode::UnknownColumn, placement->origin, "partition column is missing from the table definition"};
        const auto partitionInfo = host.findSqlServerPartitionInfo(table.database, placement->dataSpace);
        if (partitionInfo.found) {
          if (partitionInfo.dropped)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, placement->origin, "the partition scheme has been dropped in this script"};
          if (partitionInfo.parameterType && column != table.columns.end() && column->sqlType) {
            const auto &keyType = *column->sqlType;
            const auto &inputType = *partitionInfo.parameterType;
            const auto differs = [](auto a, auto b) { return a && b && a != b; };
            if (keyType.family != TypeFamily::Unknown && inputType.family != TypeFamily::Unknown &&
                (keyType.family != inputType.family || differs(keyType.bits, inputType.bits) ||
                 differs(keyType.length, inputType.length) || differs(keyType.precision, inputType.precision) ||
                 differs(keyType.scale, inputType.scale)))
              return Diagnostic{DiagnosticCode::InvalidQueryShape, placement->origin,
                                "partition column type does not match the partition function parameter type"};
          }
        }
        table.sqlServerPartitionScheme = placement->dataSpace;
      }
    }
    if (dialectScriptTraits(host.dialect).isPostgres && ddl.object == ObjectKind::Table) {
      table.postgresPartitionStrategy = ddl.postgresPartition ? ddl.postgresPartition->strategy : PgPartitionStrategy::Unpartitioned;
      table.postgresPartitionArity = ddl.postgresPartition ? ddl.postgresPartition->keys.size() : 0;
      table.postgresUnlogged = ddl.unlogged;
      table.postgresPartitionChild = ddl.postgresPartitionLink && ddl.postgresPartitionLink->action == PgPartitionLinkAction::CreateChild;
    }
    if (dialectScriptTraits(program.sourceProfile(q)).isFireboltFamily && ddl.object == ObjectKind::Table && ddl.likeTable.empty()) {
      auto &keys = table.fireboltAdvisoryKeys.emplace();
      const auto collect = [&](const auto &constraints) {
        for (const auto &entry : constraints)
          if (entry.kind == ConstraintKind::Unique) keys.push_back(entry.columns);
      };
      collect(ddl.constraints);
      for (const auto &column : ddl.definitions) collect(column.constraints);
    }
    if (ddl.likeTable.empty() && !ddl.virtualTable && !ddl.postgresPartitionLink && !ddl.snowflakeClone) {
      if (dialectScriptTraits(host.dialect).isCassandra) {
        const auto partition = [&](const auto &constraints) {
          for (const auto &constraint : constraints)
            if (constraint.kind == ConstraintKind::PrimaryKey)
              table.cqlPartitionKeyCount = constraint.cqlPartitionCount;
        };
        for (const auto &column : ddl.definitions) partition(column.constraints);
        partition(ddl.constraints);
      }
      if (dialectScriptTraits(host.dialect).isPostgres && ddl.object == ObjectKind::Table) {
        table.postgresTemporalKeys = declaredPostgresTemporalKeys(ddl);
        table.postgresTemporalKeysComplete = true;
      }
      table.primaryKeyKnown = true;
      table.primaryKey.clear();
      for (const auto &col : ddl.definitions)
        for (const auto &constraint : col.constraints)
          if (constraint.kind == ConstraintKind::PrimaryKey && !constraint.notEnforced &&
              constraint.deferrable != true)
            table.primaryKey.push_back(col.name);
      for (const auto &constraint : ddl.constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey && !constraint.notEnforced &&
            constraint.deferrable != true && !postgresWithoutOverlaps(constraint))
          table.primaryKey = constraint.columns;
      if (program.sourceExtension == SqlExtension::Spanner && ddl.object == ObjectKind::Table) {
        auto &directions = table.spannerKeyDescending.emplace(table.primaryKey.size(), false);
        for (const auto &constraint : ddl.constraints)
          if (constraint.kind == ConstraintKind::PrimaryKey)
            for (std::size_t i = 0; i < constraint.spannerKeyDescending.size(); ++i)
              directions[i] = constraint.spannerKeyDescending[i].value_or(false);
        if (table.primaryKey.empty() && std::none_of(ddl.constraints.begin(), ddl.constraints.end(),
            [](const auto &constraint) { return constraint.kind == ConstraintKind::PrimaryKey; })) {
          // An omitted key may be generated by the server. Its identity is not part of this DDL.
          table.primaryKeyKnown = false;
          table.spannerKeyDescending.reset();
        }
      }
      if(dialectScriptTraits(host.dialect).isSqlite && !table.primaryKey.empty()) {
        bool nonNull=true;
        for(const auto &name:table.primaryKey) {
          auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto &c){return host.columnNameEquals(c.name,name);});
          nonNull &= column!=table.columns.end() && column->nonNullKnown;
        }
        bool rowidAlias=false;
        if(table.primaryKey.size()==1)for(const auto &column:ddl.definitions)
          if(host.columnNameEquals(column.name,table.primaryKey[0]) && column.type.name.size()==1 &&
             fold(column.type.name[0])=="integer" && column.type.arguments.empty() &&
             (column.type.nameQuoted.empty() || !column.type.nameQuoted[0]))rowidAlias=true;
        // Ordinary SQLite TEXT / INT / composite primary keys can contain NULL.
        // WITHOUT ROWID / STRICT syntax is not covered by this frontend yet.
        if(!nonNull && !rowidAlias)table.primaryKey.clear();
      }
    }
  return {};
}
} // namespace script_context_detail
} // namespace quesail::sql::compiler
