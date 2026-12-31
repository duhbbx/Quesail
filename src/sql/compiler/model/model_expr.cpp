#include "model_internal.hpp"
#include "postgres_routine_inputs.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <charconv>
#include <cstdint>

namespace quesail::sql::compiler::model_detail {

auto Lowering::output(const ModelSelect &m, OutputUse use, bool quiet) -> TableDefinition {
    TableDefinition result;
    const bool diagnoseExclusions = !quiet && use == OutputUse::CheckExclusions;
    const auto charge = [&](std::size_t count) {
      if (!quiet) chargeColumns(count);
    };
    // Only pass catalog comments through a CTE or derived table when the
    // slot has a single direct source. An output name is not proof of origin.
    const auto inheritComment = [&](const ColumnBinding &binding) {
      if (use != OutputUse::Relation || m.kind != StatementKind::Select || m.setOperation ||
          binding.scope != m.id || binding.table >= m.tables.size()) return;
      const auto &table = m.tables[binding.table];
      if (!table.definition || binding.column >= table.definition->columns.size()) return;
      const auto &comment = table.definition->columns[binding.column].comment;
      // Repeated projections can multiply a large metadata string. Losing
      // an optional description must never make a valid query fail.
      if (comment.empty() || comment.size() > c.options.limits.sourceBytes - inheritedCommentBytes) return;
      result.columns.back().comment = comment;
      if (!quiet) inheritedCommentBytes += comment.size();
    };
    if (m.ext().googleSqlValueTable && !m.setOperation && m.ext().googleSqlValueTable->syntax.mode == GoogleSqlSelectAs::Value) {
      auto type = googleSqlEarlyValueType(m);
      if (type.structured && !type.arrayDimensions) {
        charge(type.structured->fields.size());
        for (std::size_t i = 0; i < type.structured->fields.size(); ++i) {
          const auto &field = type.structured->fields[i];
          result.columns.push_back({type.structured->names[i], valueCategory(field), std::make_shared<const SqlType>(field)});
        }
      } else {
        charge(1);
        result.arityKnown = result.complete = type.family != TypeFamily::Unknown || type.arrayDimensions ||
            !type.opaqueName.empty();
        result.columns.push_back({{}, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
      }
      return result;
    }
    if (m.ext().h2Explain) {
      charge(1);
      auto type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::H2), "CHARACTER VARYING").value_or(SqlType{});
      result.columns.push_back({"PLAN", ValueType::String, std::make_shared<const SqlType>(std::move(type))});
      return result;
    }
    if (m.ext().cockroachExplain) {
      const auto &explain = *m.ext().cockroachExplain;
      if (explain.mode == CockroachExplainMode::DistSql && !explain.analyze && !explain.has(CockroachExplainFlag::Json)) {
        // Versions and session settings can select either a text plan or
        // the legacy two-column distributed diagram result.
        result.arityKnown = result.complete = false;
        return result;
      }
      charge(1);
      result.columns.push_back({"info", ValueType::String});
      return result;
    }
    if (m.ext().postgresExplain) {
      auto format = PgExplainFormat::Text;
      for (const auto &option : m.ext().postgresExplain->options)
        if (option.kind == PgExplainOptionKind::Format)
          if (const auto *selected = std::get_if<PgExplainFormat>(&option.value))
            format = *selected;
      const auto type = format == PgExplainFormat::Json ? "json" : format == PgExplainFormat::Xml ? "xml" : "text";
      auto sql = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::Postgres), type).value_or(SqlType{});
      charge(1);
      result.columns.push_back({"QUERY PLAN", valueCategory(sql),
                                std::make_shared<const SqlType>(std::move(sql))});
      return result;
    }
    if (m.ext().sqlServerOutput && m.ext().sqlServerOutput->mode != SqlServerOutputMode::Browse) {
      charge(1);
      auto type = sqlServerSerializedType(*m.ext().sqlServerOutput);
      const auto category = valueCategory(type);
      result.columns.push_back({{}, category, std::make_shared<const SqlType>(std::move(type))});
      result.complete = false;
      return result;
    }
    const bool returning=m.kind!=StatementKind::Select;
    const auto &fields=returning?m.returning:m.projections;
    SourceRange lastExcludedStar;
    std::unordered_set<std::string> questDbOutputNames;
    std::unordered_map<std::string, std::size_t> questDbOutputSuffixes;
    const auto addQuestDbName = [&](std::string &name, bool star, bool explicitAlias, SourceRange origin) {
      if (!dialectSemanticTraits(c.dialect).isQuestDb || name.empty()) return;
      const auto key = asciiUpper(name);
      if (questDbOutputNames.insert(key).second) return;
      if (explicitAlias) {
        if (diagnoseExclusions)
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate QuestDB output alias: " + name);
        return;
      }
      const auto base = name + (star ? "" : "_");
      auto &suffix = questDbOutputSuffixes.try_emplace(asciiUpper(base), star ? 1 : 2).first->second;
      do {
        checkStop(c);
        name = base + std::to_string(suffix++);
      } while (!questDbOutputNames.insert(asciiUpper(name)).second);
    };
    for (const auto &p : fields) {
      const auto &e = m.expressions[p.expression];
      if (p.compositeFields) {
        const auto &shape = *p.compositeFields;
        chargeColumns(shape.columns.size());
        result.columns.insert(result.columns.end(), shape.columns.begin(), shape.columns.end());
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
        result.complete &= shape.complete;
        result.arityKnown &= shape.arityKnown;
      } else if (p.duckDbExpanded) {
        const auto &expansion = *p.duckDbExpanded;
        chargeColumns(expansion.columns.size());
        result.columns.insert(result.columns.end(), expansion.columns.begin(), expansion.columns.end());
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
        result.complete &= expansion.complete;
        result.arityKnown &= expansion.arityKnown;
        if (diagnoseExclusions && expansion.arityKnown) lastExcludedStar = e.origin;
      } else if (e.kind == ExprKind::Star && e.extraOrEmpty().localRecordMember) {
        if (e.extraOrEmpty().localRecord) {
          const auto &columns = e.extraOrEmpty().localRecord->columns;
          chargeColumns(columns.size());
          result.columns.insert(result.columns.end(), columns.begin(), columns.end());
        }
        result.complete &= e.extraOrEmpty().localRecord && e.extraOrEmpty().localRecord->complete;
        result.arityKnown &= e.extraOrEmpty().localRecord && e.extraOrEmpty().localRecord->arityKnown;
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      } else if (e.kind == ExprKind::Star) {
        const auto firstColumn = result.columns.size();
        bool completeStar = true, foundTable = false;
        std::vector<std::string> prefix = e.name;
        if (!prefix.empty())
          prefix.pop_back();
        auto joined = queryShapes.at(m.id);
        if (prefix.empty() && m.ext().postgresReturning && m.kind == StatementKind::Merge && m.targetTable) {
          auto sourceFirst = relationLeaves(m, m.sourceFrom, [&] { checkStop(c); });
          sourceFirst.push_back(*m.targetTable);
          joined = shapeForTables(m, sourceFirst);
        }
        if (c.options.extension == SqlExtension::DuckDb && !returning) {
          if (appendDuckDbWildcard(m, p, *joined, prefix, result, diagnoseExclusions) && diagnoseExclusions)
            lastExcludedStar = e.origin;
          continue;
        }
        const bool doris = isDorisGrammar(c.options.extension) &&
                          (!p.excludedColumns.empty() || !p.replacements.empty());
        auto modifiers = doris ? dorisWildcardColumns(m, p, joined, diagnoseExclusions) : DorisWildcardColumns{};
        const auto omittedSlot = [&](std::size_t table, std::size_t column) {
          return !modifiers.excluded.empty() && modifiers.excluded.count({table, column});
        };
        const auto replaceSlot = [&](std::size_t table, std::size_t column) {
          if (modifiers.replacements.empty()) return;
          const auto replacement = modifiers.replacements.find({table, column});
          if (replacement == modifiers.replacements.end()) return;
          const auto &value = m.expressions.at(replacement->second->expression);
          result.columns.back() = {replacement->second->target, value.type};
          if (use == OutputUse::Relation) {
            // REPLACE changes the value, so never inherit the old STRUCT
            // shape (or column comment) just because the name was reused.
            auto type = detail::dorisProjectionType(c, m, replacement->second->expression);
            if (type.structured || type.arrayDimensions || !type.opaqueName.empty() ||
                type.family != TypeFamily::Unknown) {
              result.columns.back().type = valueCategory(type);
              result.columns.back().sqlType = std::make_shared<const SqlType>(std::move(type));
            }
          }
          modifiers.replacements.erase(replacement);
        };
        result.complete &= modifiers.complete;
        result.arityKnown &= modifiers.complete;
        if (prefix.empty()) {
          charge(joined->columns.size());
          for (const auto &col : joined->columns) {
            if (col.hidden) continue;
            if (!col.bindings.empty() &&
                omittedSlot(col.bindings.front().table, col.bindings.front().column)) continue;
            result.columns.push_back({col.name,col.type});
            if (col.bindings.size() == 1) inheritComment(col.bindings.front());
            addQuestDbName(result.columns.back().name, true, false, e.origin);
            if ((returning || use == OutputUse::PostgresView || dialectSemanticTraits(c.dialect).isQuestDb ||
                 isDorisGrammar(c.options.extension) ||
                 dialectSemanticTraits(c.dialect).isTeradata || c.options.extension == SqlExtension::Athena ||
                 c.options.extension == SqlExtension::SapAse ||
                 c.options.extension == SqlExtension::Yellowbrick || (dialectSemanticTraits(c.dialect).isSqlServer && m.tables.size() == 1)) && col.bindings.size() == 1) {
              const auto &binding=col.bindings.front();
              const auto &definition=m.tables.at(binding.table).definition;
              if (definition && binding.column < definition->columns.size()) {
                const auto &source = definition->columns[binding.column];
                result.columns.back().sqlType = source.sqlType;
                if (use == OutputUse::PostgresView)
                  result.columns.back().postgresModifiersKnown = source.postgresModifiersKnown;
              }
            }
            if (!col.bindings.empty())
              replaceSlot(col.bindings.front().table, col.bindings.front().column);
          }
          result.complete &= joined->complete;
          result.arityKnown &= joined->arityKnown;
          completeStar = joined->complete;
          foundTable = !m.tables.empty();
        } else
          for (std::size_t i = 0; i < m.tables.size(); ++i) {
            if (!matchesTable(m, i, prefix, e.dialectOrEmpty().informixLocation.get()))
              continue;
            const auto &t = m.tables[i];
            if (prefix.empty() && m.ext().firebirdReturning && t.rowVersion) continue;
            foundTable = true;
            if (!t.definition) {
              result.complete = false;
              result.arityKnown = false;
              completeStar = false;
              continue;
            }
            charge(t.definition->columns.size());
            const bool absent = t.rowVersion && dmlRowVersionMayBeMissing(m, *t.rowVersion);
            for (std::size_t col = 0; col < t.definition->columns.size(); ++col) {
              if (t.definition->columns[col].hidden || omittedSlot(i, col) ||
                  (t.googleSqlUnnest && t.googleSqlUnnest->offsetColumn == col)) continue;
              result.columns.push_back(t.definition->columns[col]);
              addQuestDbName(result.columns.back().name, true, false, e.origin);
              if (absent) {
                auto &field = result.columns.back();
                field.nonNullKnown = false;
                if (field.sqlType) {
                  auto type = *field.sqlType;
                  type.nullability = Nullability::Nullable;
                  field.sqlType = std::make_shared<const SqlType>(std::move(type));
                }
              }
              replaceSlot(i, col);
            }
            result.complete &= t.definition->complete;
            result.arityKnown &= t.definition->arityKnown;
            completeStar &= t.definition->complete;
          }
        if (doris) {
          if (diagnoseExclusions && completeStar && foundTable) {
            if (result.columns.size() == firstColumn)
              c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard exclusions leave no columns to expand");
            for (const auto &[slot, unused] : modifiers.replacements) {
              (void)slot;
              c.report(DiagnosticCode::InvalidQueryShape, unused->targetOrigin,
                       "replacement target is outside this wildcard: " + unused->target);
            }
          }
        } else if (!p.excludedColumns.empty()) {
          const bool starRocks = c.options.extension == SqlExtension::StarRocks;
          const auto columnKey = [&](const auto &name) { return starRocks ? asciiUpper(name) : name; };
          std::unordered_map<std::string, bool> excluded;
          for (const auto &column : p.excludedColumns) excluded.try_emplace(columnKey(column.name.back()), false);
          const auto first = result.columns.begin() + firstColumn;
          const auto last = std::remove_if(first, result.columns.end(), [&](const auto &column) {
            checkStop(c);
            const auto entry = excluded.find(columnKey(column.name));
            if (entry == excluded.end()) return false;
            entry->second = true;
            return true;
          });
          result.columns.erase(last, result.columns.end());
          if (diagnoseExclusions && completeStar && foundTable) {
            if (starRocks) {
              if (result.columns.size() == firstColumn)
                c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard exclusions leave no columns to expand");
            } else {
              lastExcludedStar = e.origin;
            }
            if (starRocks)
              for (const auto &column : p.excludedColumns)
                if (!excluded.at(columnKey(column.name.back())))
                  c.report(DiagnosticCode::UnknownColumn, column.origin,
                           "wildcard exclusion column not found: " + column.name.back());
          }
        }
        if (!quiet && result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      } else {
        if (!quiet && result.columns.size() >= c.options.limits.columnsPerQuery)
          limit("derived output column count limit exceeded");
        charge(1);
        std::string name = p.alias;
        if (name.empty() && (e.kind == ExprKind::Name || e.kind == ExprKind::PostgresCompositeField ||
                            e.kind == ExprKind::TrinoRowField)) {
          name = e.name.back();
          if (dialectSemanticTraits(c.dialect).isSqlite && e.binding && e.binding->scope == m.id) {
            const auto &table = m.tables.at(e.binding->table);
            if (table.sqliteJsonWalk) name = table.definition->columns.at(e.binding->column).name;
          }
        }
        if (name.empty() && dialectSemanticTraits(activeProfile()).isNativePostgres)
          name = postgresOutputLabel(m, e, c.options.postgresAtLeast(14));
        if (name.empty() && e.kind == ExprKind::OracleSequenceValue) name = e.value;
        if (name.empty() && e.kind == ExprKind::VitessSequenceValue) name = "nextval";
        if (name.empty() && e.kind == ExprKind::PostgresSubstring) name = "substring";
        if (name.empty() && e.kind == ExprKind::SqlTrim && dialectSemanticTraits(c.dialect).isPostgres &&
            c.options.extension == SqlExtension::None)
          name = e.value == "LEADING" ? "ltrim" : e.value == "TRAILING" ? "rtrim" : "btrim";
        if (name.empty() && e.kind == ExprKind::MergeAction && m.ext().postgresReturning)
          name = "merge_action";
        if (name.empty() && dialectSemanticTraits(c.dialect).isPostgres && e.kind == ExprKind::Call && !e.name.empty())
          name = e.name.back();
        if (name.empty())
          result.complete = false;
        addQuestDbName(name, false, !p.alias.empty(), e.origin);
        auto sqlType = e.sqlType ? std::make_shared<const SqlType>(c.model.types.get(e.sqlType)) : nullptr;
        if (!sqlType && use == OutputUse::Relation && isDorisGrammar(c.options.extension)) {
          auto preview = detail::dorisProjectionType(c, m, p.expression);
          if (preview.arrayDimensions || preview.structured || !preview.opaqueName.empty() ||
              preview.family != TypeFamily::Unknown)
            sqlType = std::make_shared<const SqlType>(std::move(preview));
        }
        if (use == OutputUse::PostgresView)
          sqlType = postgresViewFieldType(m, e, c.options.postgresAtLeast(10));
        // ScriptContext needs declared widths before the final type pass, e.g.
        // when a SELECT INTO reads a projection through one or more CTEs.
        const bool tsql = dialectSemanticTraits(activeProfile()).isNativeSqlServer;
        if (!sqlType && tsql && e.castType) {
          auto cast = resolveDeclaredType(*e.castType, activeProfile(), TypeUse::Cast);
          if (cast.error.empty()) sqlType = std::make_shared<const SqlType>(std::move(cast.type));
        }
        if (!sqlType && (dialectSemanticTraits(c.dialect).isTeradata || dialectSemanticTraits(c.dialect).isQuestDb ||
                         (tsql && e.kind == ExprKind::Name)) &&
            e.binding && e.binding->scope == m.id && e.binding->table < m.tables.size()) {
          const auto &table = m.tables.at(e.binding->table);
          if (table.definition && e.binding->column < table.definition->columns.size())
            sqlType = table.definition->columns[e.binding->column].sqlType;
        }
        if (dialectSemanticTraits(c.dialect).isSqlServer && c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::Batch &&
            e.kind == ExprKind::Null) {
          auto type = catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::SqlServer), "int").value_or(SqlType{});
          type.nullability = Nullability::Nullable;
          sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        if (!sqlType && (dialectSemanticTraits(c.dialect).isTrino || dialectSemanticTraits(c.dialect).isGoogleSql ||
                         c.options.extension == SqlExtension::Redshift ||
                         dialectSemanticTraits(c.dialect).isSparkSql || c.options.extension == SqlExtension::SapAse ||
                         c.options.extension == SqlExtension::Yellowbrick)) {
          auto type = earlyRowSourceType(m, p.expression);
          if (type.arrayDimensions || type.structured ||
              ((c.options.extension == SqlExtension::Athena || c.options.extension == SqlExtension::SapAse ||
                c.options.extension == SqlExtension::Redshift ||
                c.options.extension == SqlExtension::Yellowbrick) &&
               (type.family != TypeFamily::Unknown || !type.opaqueName.empty())))
            sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        const auto typedCategory = sqlType ? valueCategory(*sqlType) : ValueType::Unknown;
        result.columns.push_back({std::move(name),
            typedCategory == ValueType::Unknown ? e.type : typedCategory, sqlType});
        if (e.kind == ExprKind::Name && e.binding && e.extraOrEmpty().coalescedBindings.empty())
          inheritComment(*e.binding);
      }
    }
    if (lastExcludedStar.end && result.arityKnown && result.columns.empty())
      c.report(DiagnosticCode::InvalidQueryShape, lastExcludedStar, "wildcard exclusions leave an empty projection");
    if (m.setOperation && !m.tables.empty() && m.tables.front().definition) { result.complete &= m.tables.front().definition->complete; result.arityKnown &= m.tables.front().definition->arityKnown; } return result;
  }

void Lowering::refreshDerivedTableDefinition(QueryId root) {
    if (!root || root > c.model.queries.size()) return;
    auto &query = c.model.queries[root - 1];
    if (!query.derivedTableDefinition || !query.source || query.source > c.model.queries.size()) return;
    const auto &source = c.model.queries[query.source - 1];
    const bool pgView = dialectSemanticTraits(activeProfile()).isNativePostgres &&
        query.ddl && (query.ddl->object == ObjectKind::View || query.ddl->object == ObjectKind::MaterializedView);
    const auto &descriptor = pgView && source.setOperation && source.setOperation->recursive
        ? c.model.queries.at(source.setOperation->left - 1) : source;
    const auto use = pgView ? OutputUse::PostgresView : OutputUse::Relation;
    auto refreshed = output(descriptor, use, true);
    if (refreshed.columns.size() != query.derivedTableDefinition->columns.size()) return;
    auto updated = *query.derivedTableDefinition;
    for (std::size_t i = 0; i < updated.columns.size(); ++i) {
      if (refreshed.columns[i].type != ValueType::Unknown)
        updated.columns[i].type = refreshed.columns[i].type;
      if (refreshed.columns[i].sqlType && (use != OutputUse::PostgresView || !updated.columns[i].sqlType))
        updated.columns[i].sqlType = refreshed.columns[i].sqlType;
    }
    query.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(updated));
  }

auto Lowering::lookup(const Frame &frame, const ModelExpression &e) const -> Lookup {
    Lookup result;
    const auto &m = *frame.query;
    const bool qualified = e.name.size() > 1;
    const std::vector<std::string> prefix(e.name.begin(), e.name.end() - 1);
    const auto sqliteName = dialectSemanticTraits(c.dialect).isSqlite ? asciiUpper(e.name.back()) : std::string{};
    const bool rowid = sqliteName == "ROWID" || sqliteName == "_ROWID_" || sqliteName == "OID";
    if (!qualified && frame.shape) {
      result.complete = frame.shape->complete;
      for (const auto &col : frame.shape->columns) {
        if (col.bindings.empty()) continue;
        const auto &binding = col.bindings.front();
        bool matches = (m.inspection || m.ext().vitessShow) ? asciiUpper(col.name) == asciiUpper(e.name.back())
                                                    : columnEquals(col.name, e.name.back());
        if (!matches && isDb2ForI(c.options.extension))
          for (const auto &candidate : col.bindings) {
            if (candidate.scope != m.id || candidate.table >= m.tables.size()) continue;
            const auto &table = m.tables.at(candidate.table).definition;
            if (table && candidate.column < table->columns.size()) {
              const auto &shortName = table->columns[candidate.column].db2iSystemColumn;
              if (shortName && columnEquals(shortName->name, e.name.back())) {
                matches = true;
                break;
              }
            }
          }
        if (matches) result.bindings.push_back(binding);
      }
      if (result.bindings.size() == 1 && frame.visible.size() == 1 &&
          m.tables.at(frame.visible.front()).drillFileRead)
        result.complete = true; // An inline declaration establishes this field on the only source.
      if (!rowid || !result.bindings.empty()) return result;
    }
    std::vector<ColumnBinding> hiddenRowids;
    for (auto i : frame.visible) {
      const auto &t = m.tables[i];
      if (qualified && !matchesTable(m, i, prefix, e.dialectOrEmpty().informixLocation.get()))
        continue;
      // PostgreSQL resolves the relation name before looking up the field.
      // SQLite and MySQL can instead match the table/column pair.
      if (qualified && result.qualifier && prefix.size() == 1 && dialectSemanticTraits(c.dialect).isPostgres &&
          !detail::baseTableOwner(c.dialect, c.options.extension, t).empty())
        result.ambiguousQualifier = true;
      if (qualified && prefix.size() == 1) {
        // Never infer a unique alias from a second source with the same
        // qualifier, even on dialects which match the column as well.
        if (result.qualifier) result.qualifierDeclaration = {};
        else if (t.aliasOrigin.begin < t.aliasOrigin.end && relationEquals(t.alias, prefix.front()))
          result.qualifierDeclaration = t.aliasOrigin;
      }
      result.qualifier |= qualified;
      const bool inlineDrillField = qualified && bool(t.drillFileRead);
      if (!t.definition || (!t.definition->complete && !inlineDrillField)) {
        result.complete = false;
        continue;
      }
      const auto before = result.bindings.size();
      for (std::size_t j = 0; j < t.definition->columns.size(); ++j) {
        const auto &column = t.definition->columns[j];
        if (qualified && t.googleSqlUnnest &&
            (!t.googleSqlUnnest->structElement || t.googleSqlUnnest->offsetColumn == j)) continue;
        if (t.sqliteJsonWalk && column.name == "rowid") {
          if (rowid) hiddenRowids.push_back({i, j, m.id});
        } else if (declaredColumnEquals(column, e.name.back())) {
          result.bindings.push_back({i, j, m.id});
        }
      }
      if (inlineDrillField && !t.definition->complete && result.bindings.size() == before)
        result.complete = false;
      if (qualified && rowid && t.pseudo && (m.trigger || t.alias == "excluded") && result.bindings.empty())
        result.complete = false; // SQLite implicit row identity is not published by all catalogs.
    }
    if (result.bindings.empty()) result.bindings = std::move(hiddenRowids);
    return result;
  }

void Lowering::bindCouchbaseInsertSource(ModelSelect &m, const Ctes &ctes, const Frames &outer,
                                 PendingExpressions &pending) {
    const auto &input = c.model.queries.at(m.source - 1);
    ModelTable row;
    row.query = m.source;
    row.pseudo = true;
    if (!input.ext().couchbaseProjection) {
      auto fields = output(input);
      fields.complete = fields.arityKnown = false;
      chargeColumns(fields.columns.size());
      row.definition = std::make_shared<const TableDefinition>(std::move(fields));
    }
    const Visible visible{m.tables.size()};
    m.tables.push_back(std::move(row));
    const auto shape = shapeForTables(m, visible);
    const auto &insert = *m.ext().couchbaseInsert;
    for (const auto value : {insert.key, insert.value, insert.options})
      bind(m, value, visible, false, ctes, outer, pending, shape);
  }

void Lowering::bindCouchbaseUpdates(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                            const Frames &outer, PendingExpressions &pending,
                            const std::shared_ptr<const Shape> &shape) {
    const auto publish = [&](std::size_t index) {
      const auto &binding = m.ext().couchbaseBindings[index];
      auto &locals = couchbaseLocalNames[m.id];
      const bool shadowsTarget = m.targetTable && couchbaseSourceAlias(m.tables[*m.targetTable]) == binding.name;
      if (shadowsTarget || couchbaseOuterName(outer, binding.name) || !locals.emplace(binding.name, index).second)
        c.report(DiagnosticCode::DuplicateAlias, binding.origin,
                 "Couchbase SQL++ iterator name is already in scope: " + binding.name);
    };
    const auto bindInDocument = [&](ExprId expression) {
      bind(m, expression, visible, false, ctes, outer, pending, shape);
    };
    for (const auto &term : m.ext().couchbaseUpdates) {
      for (const auto &iterator : term.iterators) {
        bindInDocument(iterator.input);
        publish(iterator.item);
        if (iterator.position) publish(*iterator.position);
      }
      bindInDocument(term.target);
      bindInDocument(term.value);
      bindInDocument(term.when);
      if (!term.iterators.empty()) couchbaseLocalNames.erase(m.id);
    }
  }

void Lowering::bindCouchbaseDeclarations(ModelSelect &m, const Visible &visible, const Ctes &ctes,
                                 const Frames &outer, PendingExpressions &pending,
                                 const std::shared_ptr<const Shape> &shape) {
    std::size_t next = 0;
    std::set<std::string_view> sources;
    if (!m.ext().couchbaseBindings.empty())
      for (const auto index : visible) sources.insert(couchbaseSourceAlias(m.tables[index]));
    const auto publish = [&] {
      const auto &binding = m.ext().couchbaseBindings[next];
      auto &locals = couchbaseLocalNames[m.id];
      if (sources.count(binding.name) || couchbaseOuterName(outer, binding.name) ||
          !locals.emplace(binding.name, next).second)
        c.report(DiagnosticCode::DuplicateAlias, binding.origin,
                 "Couchbase SQL++ variable name is already in scope: " + binding.name);
      ++next;
    };
    const auto bindValue = [&](ExprId value) {
      bind(m, value, visible, false, ctes, outer, pending, shape);
    };
    const auto is = [&](CouchbaseBindingKind kind) {
      return next < m.ext().couchbaseBindings.size() && m.ext().couchbaseBindings[next].kind == kind;
    };
    // Declarations become visible only after their initializer has been bound.
    // Nested queries are lowered while binding that initializer.
    while (is(CouchbaseBindingKind::Let)) {
      bindValue(m.ext().couchbaseBindings[next].value);
      publish();
    }
    bindValue(m.where);
    for (const auto key : m.groupBy) {
      bindValue(key);
      if (is(CouchbaseBindingKind::GroupKey) && m.ext().couchbaseBindings[next].value == key)
        publish();
    }
    if (is(CouchbaseBindingKind::GroupRows)) publish();
    while (is(CouchbaseBindingKind::Letting)) {
      bindValue(m.ext().couchbaseBindings[next].value);
      publish();
    }
  }

void Lowering::bindCouchbaseName(ModelSelect &m, ModelExpression &e, const Visible &visible, const Frames &outer) {
    if (e.name.empty() || e.localSymbol) return;
    const auto setBinding = [&](const ModelSelect &query, std::size_t index, std::size_t firstField) {
      e.dialectMut().couchbaseName = CouchbaseNameBinding{index, firstField, query.id, CouchbaseNameBinding::Kind::Document};
      const auto &table = query.tables[index];
      if (e.kind == ExprKind::Star || !table.definition || e.name.size() > firstField + 1) return;
      const bool readsValue = firstField == e.name.size() && table.couchbaseSource &&
                               table.couchbaseSource->kind != CouchbaseSourceKind::Keyspace;
      if (!readsValue && firstField == e.name.size()) return;
      const auto &field = readsValue ? table.alias : e.name[firstField];
      const auto &columns = table.definition->columns;
      const auto column = std::find_if(columns.begin(), columns.end(),
                                      [&](const auto &item) { return item.name == field; });
      if (column != columns.end()) {
        e.binding = ColumnBinding{index, static_cast<std::size_t>(column - columns.begin()), query.id};
        e.type = column->type;
      }
    };
    const auto findName = [&](const ModelSelect &query, const Visible &inputs) {
      if (const auto locals = couchbaseLocalNames.find(query.id); locals != couchbaseLocalNames.end()) {
        if (const auto name = locals->second.find(e.name.front()); name != locals->second.end()) {
          e.dialectMut().couchbaseName = CouchbaseNameBinding{name->second, 1, query.id, CouchbaseNameBinding::Kind::Variable};
          return true;
        }
      }
      for (const auto index : inputs) {
        if (couchbaseSourceAlias(query.tables[index]) == e.name.front()) {
          setBinding(query, index, 1);
          return true;
        }
      }
      return false;
    };
    if (findName(m, visible)) return;
    for (auto it = outer.rbegin(); it != outer.rend(); ++it)
      if (findName(*it->query, it->visible)) return;
    // With one document source, an unqualified path belongs to that document,
    // even when sampled metadata has never contained the field.
    if (visible.size() == 1) {
      setBinding(m, visible.front(), 0);
      return;
    }
    if (visible.empty()) {
      for (auto it = outer.rbegin(); it != outer.rend(); ++it) {
        if (it->visible.empty()) continue;
        if (it->visible.size() == 1) {
          setBinding(*it->query, it->visible.front(), 0);
          return;
        }
        break;
      }
    }
    c.report(DiagnosticCode::AmbiguousColumn, e.origin,
             "Couchbase SQL++ field requires an unambiguous document source: " + e.name.front());
  }

auto Lowering::bindRedshiftSuperPath(const Frame &frame, ModelExpression &expression) -> bool {
    ModelExpression receiver;
    // Redshift relations can be qualified through database, schema and table.
    // Only that prefix and the receiving column participate in catalog lookup.
    const auto count = std::min<std::size_t>(4, expression.name.size() - 1);
    receiver.name.assign(expression.name.begin(), expression.name.begin() + count);
    for (; !receiver.name.empty(); receiver.name.pop_back()) {
      const auto candidate = lookup(frame, receiver);
      if (!candidate.complete) return true;
      if (candidate.bindings.empty()) {
        if (candidate.qualifier) return false;
        continue;
      }
      if (candidate.bindings.size() != 1) {
        c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                 "ambiguous Redshift SUPER path receiver: " + receiver.name.back());
        return true;
      }
      const auto binding = candidate.bindings.front();
      const auto &column = frame.query->tables[binding.table].definition->columns[binding.column];
      const auto &type = column.sqlType;
      const bool unknown = type ? type->family == TypeFamily::Unknown && type->opaqueName.empty()
                                : column.type == ValueType::Unknown;
      if ((!type || type->flavor != "redshift-super") && !unknown) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Redshift path navigation requires a SUPER column");
        return true;
      }
      expression.binding = binding;
      bindRedshiftSuperAttributes(expression, receiver.name.size());
      return true;
    }
    return false;
  }

void Lowering::lowerDorisPath(ModelSelect &query, ExprId id, const DorisPath &path) {
    const auto &parts = *path.syntax;
    const auto fields = parts.size() - path.receiverParts;
    if (fields > std::min<std::size_t>(detail::dorisCollectionLimit, c.options.limits.nesting))
      limit("Doris STRUCT 字段路径超过嵌套限制");
    if (query.expressions.size() + 2 * fields > c.options.limits.nodes)
      limit("Doris STRUCT 访问超出表达式节点上限");
    auto current = std::move(query.expressions.at(id));
    const auto origin = current.origin;
    current.name.resize(path.receiverParts);
    current.nameQuoted.resize(path.receiverParts);
    current.origin = {parts.front().range.begin, parts[path.receiverParts - 1].range.end};
    for (auto i = path.receiverParts; i < parts.size(); ++i) {
      const auto receiver = static_cast<ExprId>(query.expressions.size());
      query.expressions.push_back(std::move(current));
      ModelExpression key;
      key.kind = ExprKind::String;
      key.value = parts[i].text;
      key.origin = parts[i].range;
      key.type = ValueType::String;
      const auto field = static_cast<ExprId>(query.expressions.size());
      query.expressions.push_back(std::move(key));
      current = ModelExpression{};
      current.kind = ExprKind::Subscript;
      current.value = ".";
      current.origin = {parts.front().range.begin, parts[i].range.end};
      current.operands = {receiver, field};
    }
    current.origin = origin;
    query.expressions.at(id) = std::move(current);
  }

auto Lowering::bindStructuredColumnPath(const Frame &frame, ModelExpression &expression,
                                DorisPath *doris) -> bool {
    const bool clickHouse = bool(expression.clickHouseOrEmpty().nameRanges);
    ModelExpression receiver;
    const auto count = std::min<std::size_t>(4, expression.name.size() - 1);
    receiver.name.assign(expression.name.begin(), expression.name.begin() + count);
    for (; !receiver.name.empty(); receiver.name.pop_back()) {
      checkStop(c);
      const auto candidate = lookup(frame, receiver);
      if (!candidate.complete) return true;
      if (doris && candidate.qualifier && candidate.bindings.empty()) {
        // An explicit alias wins over an equally named unqualified column.
        // Do not retry this spelling against a different (outer) relation.
        c.report(DiagnosticCode::UnknownColumn, doris->syntax->at(receiver.name.size() - 1).range,
                 "在指定的表或别名中找不到 STRUCT 列");
        return true;
      }
      if (doris && candidate.bindings.size() > 1) {
        const auto &parts = *doris->syntax;
        c.report(DiagnosticCode::AmbiguousColumn, {parts.front().range.begin, parts[receiver.name.size() - 1].range.end},
                 "STRUCT 列名不明确，请使用表别名限定");
        return true;
      }
      if (candidate.bindings.empty()) continue;
      if (candidate.bindings.size() != 1) {
        const auto &ranges = clickHouse ? *expression.clickHouseOrEmpty().nameRanges : *expression.dialectOrEmpty().trinoNameRanges;
        c.report(DiagnosticCode::AmbiguousColumn, {ranges.front().begin, ranges[receiver.name.size() - 1].end},
                 (clickHouse ? "ambiguous ClickHouse tuple column: " : "ambiguous Trino row column: ") +
                 receiver.name.back());
        return true;
      }
      if (receiver.name.size() == 1 && frame.shape) {
        for (const auto &column : frame.shape->columns) {
          if (columnEquals(column.name, receiver.name.front()) && column.bindings.size() > 1) {
            expression.extraMut().coalescedBindings = column.bindings;
            break;
          }
        }
      }
      if (expression.extraOrEmpty().coalescedBindings.empty()) expression.binding = candidate.bindings.front();
      const auto parts = static_cast<std::uint8_t>(receiver.name.size());
      if (doris) {
        doris->receiverParts = parts;
        const auto &binding = candidate.bindings.front();
        if (binding.scope == frame.query->id && binding.table < frame.query->tables.size()) {
          const auto &source = frame.query->tables[binding.table].definition;
          if (source && binding.column < source->columns.size())
            expression.type = source->columns[binding.column].type;
        }
      } else if (clickHouse) expression.clickHouseMut().tupleColumnParts = parts;
      else expression.dialectMut().trinoRowColumnParts = parts;
      return true;
    }
    return false;
  }

void Lowering::bindName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                const Frames &outer, std::shared_ptr<const Shape> shape, bool returningColumn,
                DorisPath *doris) {
    if (dialectSemanticTraits(c.dialect).isCouchbaseSql) {
      bindCouchbaseName(m, e, visible, outer);
      return;
    }
    if (mySqlTransitionRow(m.context, e)) return;
    if (c.options.extension == SqlExtension::IvorySql && m.context.ivorySqlMode == IvorySqlMode::Oracle &&
        e.kind == ExprKind::Name && e.name.size() == 1 &&
        (e.nameQuoted.empty() || !e.nameQuoted.front()) &&
        (e.name.front() == "sysdate" || e.name.front() == "systimestamp")) {
      static const auto date = [] {
        SqlType type;
        type.family = TypeFamily::Date;
        return std::make_shared<const SqlType>(std::move(type));
      }();
      static const auto timestamp = [] {
        SqlType type;
        type.family = TypeFamily::Timestamp;
        type.timeZone = TimeZoneKind::With;
        return std::make_shared<const SqlType>(std::move(type));
      }();
      e.extraMut().routineType = e.name.front() == "sysdate" ? date : timestamp;
      e.kind = ExprKind::Call;
      e.routineKind = RoutineKind::Scalar;
      e.routineResolved = true;
      e.routineVolatility = FunctionVolatility::Stable;
      return;
    }
    if (dialectSemanticTraits(c.dialect).isIoTDbTree) {
      // IoTDB aligns device paths independently; incomplete schema or an
      // absent measurement produces no matches, rather than an unknown-column error.
      if (e.kind != ExprKind::Name || e.name.size() != 1 || visible.size() != 1) return;
      const auto index = visible.front();
      const auto &table = m.tables[index];
      if (!table.definition) return;
      const auto &columns = table.definition->columns;
      for (std::size_t i = 0; i < columns.size(); ++i) {
        checkStop(c);
        if (columns[i].name != e.name.front()) continue;
        e.binding = ColumnBinding{index, i, m.id};
        e.type = columns[i].type;
        return;
      }
      return;
    }
    if (e.value=="MYSQL_ROUTINE_INTEGER") {
      // stable_integer's ident denotes a stored-program local, even when a
      // query column has the same spelling. It is not a general column expr.
      if (!e.localSymbol)
        c.report(DiagnosticCode::UnknownColumn,e.origin,
                 "this MySQL window argument requires a declared routine integer variable");
      return;
    }
    // A colon explicitly selects a Firebird record variable. An unadorned
    // qualifier can instead refer to a SQL table or RETURNING row version.
    const bool firebirdImplicitRecord = m.context.firebirdPsql && e.extraOrEmpty().localRecordMember &&
        m.context.environment == SemanticEnvironment::Sql && e.kind == ExprKind::Name;
    const auto iterand = e.oracleOrEmpty().iteratorSymbol;
    if (e.duckDbOrEmpty().lambdaSymbol || e.name.empty() ||
        (iterand && outer.empty() && m.context.localPolicy == LocalNamePolicy::PreferLocals) ||
        (e.localSymbol && !firebirdImplicitRecord &&
        m.context.localPolicy == LocalNamePolicy::PreferLocals))
      return;
    auto local = e.localSymbol;
    const auto bindSequence = [&] {
      if (!detail::oracleSequenceProfile(activeProfile()) ||
          e.kind != ExprKind::Name || local || iterand || e.extraOrEmpty().localRecord || e.name.size() < 2 || e.name.size() > 3 ||
          !isOracleSequenceMember(e.name.back())) return false;
      if (returningColumn) {
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "Oracle RETURNING row versions cannot qualify a sequence");
        return true;
      }
      e.kind = ExprKind::OracleSequenceValue;
      e.value = std::move(e.name.back());
      e.name.pop_back();
      if (!e.nameQuoted.empty()) e.nameQuoted.pop_back();
      e.type = ValueType::Decimal;
      return true;
    };
    Frames frames = outer;
    frames.push_back({&m, visible, shape});
    const bool qualified = e.name.size() > 1, star = e.kind == ExprKind::Star;
    const auto versionColumn = dialectSemanticTraits(c.dialect).isOracle && !star
        ? oracleVersionColumnType(e.name.back()) : std::optional<SqlType>{};
    const bool oracleImplicit = dialectSemanticTraits(c.dialect).isOracle && !star && !local &&
        (e.nameQuoted.empty() || !e.nameQuoted.back()) &&
        (m.kind == StatementKind::Select || m.kind == StatementKind::Update || m.kind == StatementKind::Delete);
    const bool returningRowid = returningColumn && e.name.back() == "ROWID";
    const bool rowLocator = returningRowid || (oracleImplicit && e.name.back() == "ROWID");
    const std::vector<std::string> prefix = (versionColumn || rowLocator) && qualified
        ? std::vector<std::string>(e.name.begin(), e.name.end() - 1) : std::vector<std::string>{};
    bool sqliteQualifierFound = false;
    for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
      if (dialectSemanticTraits(c.dialect).isGoogleSql && e.name.size() <= 2) {
        const auto source = std::find_if(it->visible.begin(), it->visible.end(), [&](const auto index) {
          const auto &table = it->query->tables[index];
          const bool valueTable = table.googleSqlUnnest ||
              (table.query && c.model.queries.at(table.query - 1).ext().googleSqlValueTable);
          const std::string_view alias = index < it->query->scope.tables.size() ? std::string_view(it->query->scope.tables[index].name) : std::string_view{};
          return valueTable && !alias.empty() && relationEquals(alias, e.name.front());
        });
        if (source != it->visible.end()) {
          const auto &table = it->query->tables[*source];
          if (!qualified && !star) {
            e.extraMut().rowBinding = RowBinding{*source, it->query->id};
            return;
          }
          if (qualified && table.definition && table.definition->complete) {
            bool scalar = false;
            if (table.googleSqlUnnest) scalar = !table.googleSqlUnnest->structElement;
            else {
              const auto type = googleSqlEarlyValueType(c.model.queries.at(table.query - 1));
              scalar = !type.structured || type.arrayDimensions;
            }
            if (scalar) {
              c.report(DiagnosticCode::InvalidQueryShape, e.origin, "a scalar GoogleSQL value table has no fields");
              return;
            }
          }
        }
      }
      auto found = lookup(*it, e);
      if (found.ambiguousQualifier) {
        c.report(DiagnosticCode::AmbiguousColumn, e.origin, "ambiguous table qualifier: " + e.name.front());
        return;
      }
      if (doris && !local && !iterand && !star && qualified && !found.qualifier &&
          found.complete && found.bindings.empty() && bindStructuredColumnPath(*it, e, doris))
        return;
      if (!star && qualified && found.complete && found.bindings.empty() &&
          (e.dialectOrEmpty().trinoNameRanges || (e.clickHouseOrEmpty().nameRanges && !found.qualifier)) &&
          bindStructuredColumnPath(*it, e)) return;
      if (c.options.extension == SqlExtension::Redshift && !local && !star && qualified && found.bindings.empty()) {
        if (found.qualifier) {
          const auto source = std::find_if(it->visible.begin(), it->visible.end(), [&](auto index) {
            const auto &table = it->query->tables.at(index);
            return table.redshiftSuperSource && table.redshiftSuperSource->syntax.kind != RedshiftSuperSourceKind::Unnest &&
                relationEquals(table.alias, e.name.front());
          });
          if (source != it->visible.end()) {
            e.binding = ColumnBinding{*source, 0, it->query->id};
            bindRedshiftSuperAttributes(e, 1);
            return;
          }
        }
        if ((!found.qualifier || e.name.size() > 2) && bindRedshiftSuperPath(*it, e)) return;
      }
      if (qualified && !found.qualifier)
        continue;
      if (qualified && (star || !found.complete || !found.bindings.empty()) &&
          !local && !iterand && !e.extraOrEmpty().localRecordMember)
        e.extraMut().qualifierDeclaration = found.qualifierDeclaration;
      // ROWID belongs to a row source. ROWNUM belongs to the query block.
      // Never manufacture either column in the catalog or expand it in SELECT *.
      if ((oracleImplicit || (dialectSemanticTraits(activeProfile()).supportsOpenGaussOracleCompat && !e.nameQuoted.empty() && !e.nameQuoted.front())) &&
          !qualified && asciiUpper(e.name.back()) == "ROWNUM" && found.bindings.empty()) {
        e.value = "ORACLE_ROWNUM"; e.type = ValueType::Integer; return;
      }
      if (rowLocator && found.bindings.empty()) {
        std::size_t sources = 0;
        for (const auto i : it->visible) {
          const auto &table = it->query->tables[i];
          if (!table.query && !table.pseudo && !table.name.empty() &&
              (!qualified || matchesTable(*it->query, i, prefix))) ++sources;
        }
        if (sources == 1) {
          e.value = returningRowid ? "ORACLE_RETURNING_ROWID" : "ORACLE_ROWID";
          return;
        }
        if (sources > 1) {
          c.report(DiagnosticCode::AmbiguousColumn, e.origin, "ROWID names more than one relation");
          return;
        }
      }
      if (firebirdImplicitRecord && found.qualifier) {
        local = e.localSymbol = 0;
        if (auto *extra = e.ext.get()) {
          extra->localRecordMember = false;
          extra->localRecordMembers = 0;
          extra->localRecord.reset();
        }
        e.type = ValueType::Unknown;
      }
      const auto bindRow = [&] {
        const bool triggerRow = it->query->trigger && it->query->trigger->postgres;
        const bool wholeRow = !star && !qualified &&
            hasFeatureGrammar(activeProfile(), SqlFeature::PostgresCompositeFields);
        if (!it->query->ext().postgresReturning && !it->query->ext().firebirdReturning && !triggerRow && !wholeRow) return false;
        std::optional<std::size_t> matched;
        for (const auto index : it->visible) {
          const auto &table = it->query->tables.at(index);
          const auto alias = table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
          if ((table.rowVersion || (triggerRow && table.pseudo) || (wholeRow && !table.pseudo)) &&
              !alias.empty() && relationEquals(alias, e.name.front())) {
            if (matched) {
              c.report(DiagnosticCode::AmbiguousColumn, e.origin, "ambiguous whole-row name: " + e.name.front());
              return true;
            }
            matched = index;
            if (!wholeRow || detail::baseTableOwner(c.dialect, c.options.extension, table).empty()) break;
          }
        }
        if (!matched) return false;
        e.extraMut().rowBinding = RowBinding{*matched, it->query->id};
        return true;
      };
      if (outputUsage.enabled() && star && qualified) {
        const std::vector<std::string> qualifier(e.name.begin(), e.name.end() - 1);
        for (const auto index : it->visible) {
          if (!outputUsage.inspectSource()) break;
          if (it->query->tables[index].query &&
              (index >= it->query->scope.tables.size() || matchesTable(*it->query, index, qualifier)))
            outputUsage.whole(it->query->tables[index]);
        }
      }
      if (star) {
        if (e.extraOrEmpty().localRecordMember && m.context.localPolicy == LocalNamePolicy::ErrorOnConflict)
          c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                   "procedural record conflicts with relation: " + e.name.front());
        else if (e.value == "POSTGRES_WHOLE_ROW" && qualified) {
          const std::vector<std::string> qualifier(e.name.begin(), e.name.end() - 1);
          for (const auto index : it->visible) {
            if (!matchesTable(*it->query, index, qualifier)) continue;
            e.extraMut().rowBinding = RowBinding{index, it->query->id};
            break;
          }
        } else if (e.name.size() == 2) bindRow();
        return;
      }
      if (versionColumn && found.bindings.empty() && !local) {
        for (const auto tableIndex : it->visible) {
          const auto &table = it->query->tables.at(tableIndex);
          if (!table.oracleFlashback || !table.oracleFlashback->versions ||
              (qualified && !matchesTable(*it->query, tableIndex, prefix))) continue;
          e.oracleMut().versionColumn = true;
          e.type = valueCategory(*versionColumn);
          return;
        }
      }
      if (!found.complete) {
        // A qualified name can still identify the owner without columns.
        if (qualified && found.qualifier && !local &&
            (it->query->id != m.id || m.scope.parent) && postgresPaginationScopes.count(it->query->id)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "PostgreSQL pagination cannot reference a column of the current query");
          return;
        }
        // No binding is emitted for this reference. It could still read a
        // projected field from a visible source or a correlated outer frame.
        if (outputUsage.enabled() && !qualified) {
          const auto equal = [&](std::string_view a, std::string_view b) { return columnEquals(a, b); };
          for (auto scope = it; scope != frames.rend() && outputUsage.enabled(); ++scope) {
            for (const auto index : scope->visible) {
              if (!outputUsage.inspectSource()) break;
              const auto &input = scope->query->tables[index];
              if (!input.query) continue;
              if (index >= scope->query->scope.tables.size() ||
                  relationEquals(scope->query->scope.tables[index].name, e.name.front()))
                outputUsage.whole(input);
              else
                outputUsage.possible(input, e.name.front(), equal);
            }
          }
        }
        if (local) {
          // An Oracle cursor formal keeps its source name when regenerated.
          // Leave its unqualified SQL reference unresolved until metadata
          // determines whether a column shadows it.
          const auto exact = [&](const auto &candidate) {
            return candidate.symbol == local &&
                   (dialectSemanticTraits(c.dialect).isSqlAnywhere ||
                    (candidate.name == e.name && candidate.preserveUnresolvedSpelling));
          };
          if (std::any_of(m.context.localSymbols().begin(), m.context.localSymbols().end(), exact)) {
            e.localSymbol = 0;
            e.type = ValueType::Unknown;
          } else {
            c.report(DiagnosticCode::UnsupportedSyntax, e.origin,
                     "cannot resolve column/local-variable precedence without "
                     "complete table metadata");
          }
        }
        return; // Unresolved local tables may shadow outer columns.
      }
      if (local && !found.bindings.empty()) {
        if (m.context.localPolicy == LocalNamePolicy::ErrorOnConflict) {
          c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                   "procedural variable conflicts with column: " +
                       e.name.back());
          return;
        }
        e.localSymbol = 0;
        if (auto *extra = e.ext.get()) {
          extra->localRecordMember = false;
          extra->localRecordMembers = 0;
          extra->localRecord.reset();
        }
      }
      // SQLite applies USING/NATURAL to a shared short qualifier too.
      // Use the join's actual output (including right/full join semantics)
      // only when this qualifier names the entire visible input.
      if (dialectSemanticTraits(c.dialect).isSqlite && e.name.size() == 2 && found.bindings.size() > 1 &&
          it->shape && it->shape->complete &&
          std::all_of(it->visible.begin(), it->visible.end(), [&](auto index) {
            return relationEquals(e.name.front(), it->query->scope.tables.at(index).name);
          })) {
        const ShapeColumn *merged = nullptr;
        for (const auto &column : it->shape->columns) {
          if (!columnEquals(column.name, e.name.back())) continue;
          if (merged) {
            merged = nullptr;
            break;
          }
          merged = &column;
        }
        if (merged && !merged->bindings.empty()) {
          if (merged->bindings.size() == 1) e.binding = merged->bindings.front();
          else e.extraMut().coalescedBindings = merged->bindings;
          e.type = merged->type;
          return;
        }
      }
      if (found.bindings.size() > 1) {
        c.report(DiagnosticCode::AmbiguousColumn, e.origin,
                 "ambiguous column: " + e.name.back());
        return;
      }
      if (found.bindings.size() == 1) {
        if (e.oracle()) {
          e.oracleMut().iteratorSymbol = 0;
          e.oracleMut().collectionValue.reset();
        }
        if (!qualified && it->shape)
          for (const auto &col : it->shape->columns)
            if (columnEquals(col.name, e.name.back()) &&
                col.bindings.size() > 1) {
              e.extraMut().coalescedBindings = col.bindings;
              e.type = col.type;
              return;
            }
        e.binding = found.bindings[0];
        e.type = it->query->tables[e.binding->table]
                     .definition->columns[e.binding->column]
                     .type;
        return;
      }
      if (qualified) {
        // SQLite looks up the qualifier and column as a pair. Even if the
        // alias exists here, the matching column may be in an outer SELECT.
        // Incomplete metadata and ambiguous matches have already stopped us.
        if (dialectSemanticTraits(c.dialect).isSqlite && e.name.size() == 2) {
          sqliteQualifierFound = true;
          continue;
        }
        if (local || iterand)
          return;
        if (bindSequence()) return;
        c.report(DiagnosticCode::UnknownColumn, e.origin,
                 "column not found in the nearest matching table scope");
        return;
      }
      if (e.name.size() == 1 && bindRow()) return;
    }
    if (local || iterand) return;
    if (bindSequence()) return;
    if ((c.options.extension == SqlExtension::ClickHouse || c.options.extension == SqlExtension::OpenGauss || c.options.extension == SqlExtension::DuckDb) && e.name.size() == 1 &&
        std::any_of(frames.rbegin(), frames.rend(), [&](const Frame &f) {
          return std::any_of(f.query->projections.begin(), f.query->projections.end(),
              [&](const auto &p) { return !p.alias.empty() && columnEquals(p.alias, e.name.front()); });
        })) { e.type = ValueType::Unknown; return; }
    if (e.extraOrEmpty().localRecord && e.extraOrEmpty().localRecord->complete) {
      c.report(DiagnosticCode::UnknownColumn, e.origin, "field not found in procedural record: " + e.name.back());
      return;
    }
    if (sqliteQualifierFound) {
      c.report(DiagnosticCode::UnknownColumn, e.origin, "column not found in matching SQLite scopes: " + e.name.back());
      return;
    }
    // For an unresolved a.column, highlight just a (including its quotes).
    // Do not split dotted or quoted identifiers by searching the source text.
    auto range = e.origin;
    if (qualified && e.name.size() == 2) {
      auto token = std::lower_bound(c.tokens.begin(), c.tokens.end(), range.begin,
          [](const Token &t, std::size_t offset) { return t.range.begin < offset; });
      while (token != c.tokens.end() && token->range.end <= range.end &&
             (token->kind == TokenKind::Comment || (token->kind == TokenKind::Symbol && token->value == "("))) ++token;
      if (token != c.tokens.end() && token->range.end <= range.end &&
          (token->kind == TokenKind::Identifier || token->kind == TokenKind::Word)) range = token->range;
    }
    if (qualified && ((dialectSemanticTraits(c.dialect).isSparkSql && std::any_of(frames.rbegin(), frames.rend(), [&](const Frame &f) { return std::any_of(f.visible.begin(), f.visible.end(), [&](auto idx) { const auto &t = f.query->tables[idx]; return !t.definition || !t.definition->complete || std::any_of(t.definition->columns.begin(), t.definition->columns.end(), [&](const auto &col) { return columnEquals(col.name, e.name.front()); }); }); })) || (c.options.extension == SqlExtension::DuckDb && std::any_of(frames.rbegin(), frames.rend(), [&](const Frame &f) { return std::any_of(f.visible.begin(), f.visible.end(), [&](auto idx) { const auto &t = f.query->tables[idx]; return !t.definition || !t.definition->complete || std::any_of(t.definition->columns.begin(), t.definition->columns.end(), [&](const auto &col) { return columnEquals(col.name, e.name.front()); }); }); })) || (c.options.extension == SqlExtension::BigQuery && e.name.size() >= 3 && std::any_of(frames.rbegin(), frames.rend(), [&](const Frame &f) { return std::any_of(f.visible.begin(), f.visible.end(), [&](auto idx) { const auto &t = f.query->tables[idx]; const auto &rel = t.alias.empty() && !t.name.empty() ? t.name.back() : t.alias; return !rel.empty() && relationEquals(rel, e.name.front()) && (!t.definition || !t.definition->complete); }); })) || (dialectSemanticTraits(c.dialect).isSqlServer && std::any_of(frames.rbegin(), frames.rend(), [&](const Frame &f) { return std::any_of(f.visible.begin(), f.visible.end(), [&](auto idx) { const auto &t = f.query->tables[idx]; return t.name.size() == 1 && asciiUpper(t.name.front()) == "VECTOR_SEARCH"; }); }) && [&] { auto it = std::lower_bound(c.tokens.begin(), c.tokens.end(), m.origin.begin, [](const Token &t, std::size_t off) { return t.range.begin < off; }); for (; it != c.tokens.end() && it->range.end <= m.origin.end; ++it) { if (it->kind == TokenKind::Word && asciiUpper(it->value) == "VECTOR_SEARCH" && it + 1 < c.tokens.end() && it[1].value == "(") { int pd = 0; for (auto q = it + 1; q != c.tokens.end() && q->range.end <= m.origin.end; ++q) { if (q->kind == TokenKind::Symbol && q->value == "(") ++pd; else if (q->kind == TokenKind::Symbol && q->value == ")") { if (--pd == 0) break; } else if (pd == 1 && q->kind == TokenKind::Word && asciiUpper(q->value) == "AS" && q + 1 < c.tokens.end() && (q[1].kind == TokenKind::Word || q[1].kind == TokenKind::Identifier) && columnEquals(q[1].value, e.name.front())) return true; } } } return false; }()))) { e.type = ValueType::Unknown; return; } else if (!qualified && c.options.extension == SqlExtension::ClickHouse) { auto it = std::lower_bound(c.tokens.begin(), c.tokens.end(), m.origin.begin, [](const Token &t, std::size_t off) { return t.range.begin < off; }); for (; it != c.tokens.end() && it->range.end <= m.origin.end; ++it) { if (it->kind == TokenKind::Word && asciiUpper(it->value) == "AS" && it + 2 < c.tokens.end() && (it[1].kind == TokenKind::Word || it[1].kind == TokenKind::Identifier) && columnEquals(it[1].value, e.name.front()) && it[2].kind == TokenKind::Symbol && (it[2].value == ")" || it[2].value == ",")) { bool inCast = false; int pd = 0; for (auto q = it; q != c.tokens.begin() && it - q < 32;) { --q; if (q->kind == TokenKind::Symbol && q->value == ")") ++pd; else if (q->kind == TokenKind::Symbol && q->value == "(") { if (pd == 0) { if (q > c.tokens.begin() && q[-1].kind == TokenKind::Word && asciiUpper(q[-1].value) == "CAST") inCast = true; break; } --pd; } } if (!inCast) { e.type = ValueType::Unknown; return; } } } }
    c.report(DiagnosticCode::UnknownColumn, range, qualified ? "unknown or out-of-scope table qualifier" : "column not found: " + e.name.back());
  }

auto Lowering::namedActualsMatch(const RoutineDefinition &routine,
                         const std::vector<std::string_view> &named) const -> bool {
    if (named.empty() || !routine.parameters) return true;
    const auto &formals = *routine.parameters;
    std::vector<bool> assigned(formals.size());
    for (std::size_t i = 0; i < named.size(); ++i) {
      std::size_t position = i;
      if (!named[i].empty()) {
        const auto parameter = std::find_if(formals.begin(), formals.end(), [&](const auto &formal) {
          return formal.name == named[i] || (c.options.extension == SqlExtension::DuckDb &&
                 asciiUpper(formal.name) == asciiUpper(named[i])) || (dialectSemanticTraits(c.dialect).isSqlServer && catalog &&
                                             catalog->columnNameEquals(formal.name, named[i]));
        });
        if (parameter == formals.end() || (parameter->variadic && dialectSemanticTraits(c.dialect).isPostgres))
          return false;
        position = std::size_t(parameter - formals.begin());
      }
      if (position >= formals.size()) {
        if (routine.variadic && named[i].empty()) continue;
        return false;
      }
      if (assigned[position]) return false;
      assigned[position] = true;
    }
    for (std::size_t i = 0; i < formals.size(); ++i)
      if (!assigned[i] && formals[i].defaultKnown && !formals[i].hasDefault && !formals[i].variadic)
        return false;
    return true;
  }

void Lowering::bindOracleRecordConstructor(ModelSelect &query, ModelExpression &call, const RoutineDefinition &routine) {
    if (!c.options.oracleAtLeast(18)) {
      c.report(DiagnosticCode::UnsupportedVersion, call.origin, "record qualified expressions require Oracle 18 or later");
      return;
    }
    call.oracleMut().recordConstructor = routine.oracleRecordType;
    const auto &fields = *routine.parameters;
    std::vector<bool> initialized(fields.size());
    std::unordered_map<std::string_view, std::size_t> offsets;
    if (std::any_of(call.operands.begin(), call.operands.end(), [&](auto id) {
          return query.expressions.at(id).kind == ExprKind::NamedArgument;
        })) {
      offsets.reserve(fields.size());
      for (std::size_t i = 0; i < fields.size(); ++i) offsets.emplace(fields[i].name, i);
    }
    std::size_t next = 0;
    for (std::size_t i = 0; i < call.operands.size(); ++i) {
      checkStop(c);
      auto &argument = query.expressions.at(call.operands[i]);
      const bool named = argument.kind == ExprKind::NamedArgument;
      if (named && argument.name.front() == "OTHERS" && (argument.nameQuoted.empty() || !argument.nameQuoted.front())) {
        if (!c.options.oracleAtLeast(21))
          c.report(DiagnosticCode::UnsupportedVersion, argument.origin, "record OTHERS requires Oracle 21 or later");
        else if (i + 1 != call.operands.size())
          c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "OTHERS must follow all explicit record fields");
        else if (std::find(initialized.begin(), initialized.end(), false) == initialized.end())
          c.report(DiagnosticCode::RoutineArgumentCount, argument.origin, "OTHERS has no remaining record fields");
        else {
          argument.oracleMut().recordOthers = true;
          const auto &value = query.expressions.at(argument.operands.front());
          if (value.kind == ExprKind::Null)
            for (std::size_t field = 0; field < fields.size(); ++field)
              if (!initialized[field] && fields[field].notNull) {
                c.report(DiagnosticCode::InvalidQueryShape, value.origin, "record OTHERS cannot initialize a NOT NULL field with NULL");
                break;
              }
        }
        continue;
      }
      std::size_t index = next;
      if (named) {
        const auto field = offsets.find(argument.name.front());
        if (field == offsets.end()) {
          c.report(DiagnosticCode::RoutineArgumentName, argument.origin,
                   "unknown record constructor field: " + argument.name.front());
          continue;
        }
        index = field->second;
      } else {
        ++next;
      }
      if (index >= fields.size())
        c.report(DiagnosticCode::RoutineArgumentCount, argument.origin, "too many record constructor arguments");
      else if (initialized[index])
        c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "record constructor field initialized more than once");
      else {
        initialized[index] = true;
        const auto &value = named ? query.expressions.at(argument.operands.front()) : argument;
        if (fields[index].notNull && value.kind == ExprKind::Null)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "cannot initialize a NOT NULL record field with NULL");
      }
    }
  }

void Lowering::validateSqlServerTableArguments(const ModelStatement &query, const std::vector<ExprId> &arguments,
                                       std::size_t count, const RoutineDefinition &routine) {
    if (!routine.parameters) return;
    const auto &formals = *routine.parameters;
    for (std::size_t index = 0; index < count; ++index) {
      checkStop(c);
      const auto *value = &query.expressions.at(arguments.at(index));
      std::size_t position = index;
      if (value->kind == ExprKind::NamedArgument) {
        const auto formal = std::find_if(formals.begin(), formals.end(), [&](const auto &parameter) {
          return columnEquals(parameter.name, value->name.front());
        });
        if (formal == formals.end()) continue;
        position = std::size_t(formal - formals.begin());
        value = &query.expressions.at(value->operands.front());
      }
      if (position >= formals.size()) continue;
      const auto &formal = formals[position];
      const bool output = value->kind == ExprKind::OutputArgument;
      if (output) value = &query.expressions.at(value->operands.front());
      const auto *table = value->kind == ExprKind::Parameter
          ? sqlServerLocalTableBinding(query.context, value->value) : nullptr;
      if (!formal.sqlServerReadOnly) {
        if (table)
          c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                   "a scalar parameter cannot receive a table variable: @" + formal.name);
        continue;
      }
      if (value->kind == ExprKind::Default) continue;
      if (output || value->kind != ExprKind::Parameter || value->sqlServerOrEmpty().scalar || value->localSymbol) {
        c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                 "parameter @" + formal.name + " requires a read-only table input");
      } else if (table && ((!table->declaredType && !table->readOnly) ||
                 (table->declaredType && formal.sqlServerTableType &&
                  !sqlServerSameTableType(catalog, *table->declaredType, *formal.sqlServerTableType)))) {
        c.report(DiagnosticCode::InvalidQueryShape, value->origin,
                 "parameter @" + formal.name + " requires table type " + formal.typeName);
      }
    }
  }

// Resolve only native identities that are already known during binding.
// Literal strings, unknown parameters and broad ValueTypes are not evidence
// for a particular overload. Leave coercion decisions to the server.
static std::string_view postgresArgumentIdentity(const ModelSelect &owner, ExprId id) {
  if (!id || id >= owner.expressions.size()) return {};
  const auto &arg = owner.expressions[id];
  if (arg.kind == ExprKind::Cast && arg.castType)
    return postgresRoutineInputName(*arg.castType);
  if (arg.kind == ExprKind::Boolean) return "boolean";
  if (arg.kind == ExprKind::Number && !arg.value.empty() && arg.value.size() <= 19 &&
      arg.value.front() >= '0' && arg.value.front() <= '9') {
    std::int64_t value = 0;
    const auto end = arg.value.data() + arg.value.size();
    const auto parsed = std::from_chars(arg.value.data(), end, value);
    if (parsed.ec == std::errc{} && parsed.ptr == end)
      return value <= 2147483647 ? "integer" : "bigint";
  }
  if (arg.kind != ExprKind::Name || !arg.binding || arg.binding->scope != owner.id ||
      arg.binding->table >= owner.tables.size()) return {};
  const auto &table = owner.tables[arg.binding->table].definition;
  if (!table || arg.binding->column >= table->columns.size()) return {};
  const auto &type = table->columns[arg.binding->column].sqlType;
  if (!type || !type->opaqueName.empty() || type->structured || type->arrayDimensions ||
      !type->flavor.empty()) return {};
  switch (type->family) {
  case TypeFamily::Date: return "date";
  case TypeFamily::Boolean: return "boolean";
  case TypeFamily::VarCharacter: return "varchar";
  case TypeFamily::Integer:
    if (type->bits == 16) return "smallint";
    if (type->bits == 32) return "integer";
    if (type->bits == 64) return "bigint";
    break;
  default: break;
  }
  return {};
}

static const RoutineDefinition *postgresExactScalar(const std::vector<RoutineDefinition> &candidates,
                                                     const ModelSelect &owner, const ModelExpression &call) {
  const auto count = call.operands.size();
  if (candidates.size() < 2 || candidates.size() > 128 || !count || count > 100) return nullptr;
  PostgresRoutineInputs actual;
  actual.reserve(count);
  for (const auto id : call.operands) {
    const auto type = postgresArgumentIdentity(owner, id);
    if (type.empty()) return nullptr;
    actual.push_back(type);
  }
  const RoutineDefinition *exact = nullptr;
  for (const auto &candidate : candidates) {
    if (count < candidate.minArguments || (!candidate.variadic && count > candidate.maxArguments)) continue;
    if (candidate.kind != RoutineKind::Scalar || count != candidate.maxArguments) return nullptr;
    const auto signature = postgresRoutineInputs(candidate);
    if (!signature) return nullptr;
    if (*signature != actual) continue;
    if (exact) return nullptr;
    exact = &candidate;
  }
  return exact;
}

auto Lowering::validateRoutine(const std::vector<std::string> &name,
                            std::size_t arguments, bool procedure,
                            SourceRange origin, ModelExpression *call,
                            const std::vector<std::string_view> &named,
                            bool executedModule, ModelSelect *owner,
                            bool rowSource,
                            std::shared_ptr<const std::vector<RoutineFormalParameter>> *macroFormals) -> ValueType {
    // The native JSON productions take precedence over unqualified stored
    // functions. A complete routine catalog need not list server built-ins.
    if (!procedure && !rowSource && call && name.size() == 1 &&
        dialectSemanticTraits(c.dialect).isMySqlOrMariaDb &&
        (call->nameQuoted.empty() || !call->nameQuoted.front())) {
      const auto spelling = asciiUpper(name.front());
      if (mySqlJsonFunction(activeProfile(), spelling) || mySqlJsonAggregate(activeProfile(), spelling) ||
          call->mysqlOrEmpty().jsonValue) {
        const auto op = builtinOperator(activeProfile(), name, call->nameQuoted, arguments);
        return op ? op->fixedResult : ValueType::Unknown;
      }
    }
    // An unqualified PostgreSQL keyword expression cannot be shadowed
    // by a routine with the same name. Quoted and qualified calls can.
    if (!procedure && call && dialectSemanticTraits(activeProfile()).isNativePostgres &&
        name.size() == 1 && (call->nameQuoted.empty() || !call->nameQuoted.front())) {
      const auto keyword = asciiUpper(name.front());
      if (keyword == "NULLIF" || keyword == "COALESCE" || extremumName(keyword)) return ValueType::Unknown;
    }
    const bool damengModule = procedure && c.options.extension == SqlExtension::Dameng;
    const auto scalarModule = [&](const RoutineDefinition &routine) {
      if (damengModule) return damengModuleFunction(routine);
      return executedModule && !routine.procedure &&
          (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown);
    };
    // DMSQL permits output parameters in standalone module calls, but not
    // when reading a function result in SELECT. Check each overload only
    // after arity and named associations match, including script declarations.
    const bool damengSelect = c.options.extension == SqlExtension::Dameng && call && !procedure && owner &&
        owner->kind == StatementKind::Select && names.environment == SemanticEnvironment::Sql;
    bool outputMismatch = false;
    const auto reportOutputMismatch = [&] {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "a Dameng SELECT cannot invoke a function with OUT or IN OUT parameters");
    };
    bool localName = false, matched = false, matchingArity = false;
    const auto accepts = [&](const RoutineDefinition &routine) {
      if (arguments < routine.minArguments || (!routine.variadic && arguments > routine.maxArguments))
        return false;
      matchingArity = true;
      if (!namedActualsMatch(routine, named)) return false;
      if (damengSelect && damengOutputSignature(routine)) {
        outputMismatch = true;
        return false;
      }
      return true;
    };
    ValueType result = ValueType::Unknown;
    const RoutineDefinition *sqlServerSignature = nullptr;
    bool matchedMultiple = false;
    const auto validateTableArguments = [&] {
      if (sqlServerSignature && !matchedMultiple)
        validateSqlServerTableArguments(*owner, call ? call->operands : owner->arguments, arguments,
                                        *sqlServerSignature);
    };
    auto merge = [&](const RoutineDefinition &routine) {
      if (dialectSemanticTraits(c.dialect).isSqlServer && owner) {
        matchedMultiple |= bool(sqlServerSignature);
        sqlServerSignature = &routine;
      }
      const auto macro = names.environment == SemanticEnvironment::Sql ? routine.oracleSqlMacro : std::nullopt;
      const auto type = macro ? ValueType::Unknown : routine.resultType;
      const auto sqlType = macro ? nullptr : routine.sqlType;
      if (macro) {
        const auto status = featureStatus(c.dialect, c.options, oracleMacroFeature(*macro));
        if (status != FeatureStatus::Available)
          c.report(status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                                                                   DiagnosticCode::UnsupportedSyntax,
                   origin, "this SQL macro invocation requires a compatible Oracle version");
        else if ((*macro == OracleSqlMacroKind::Table) != rowSource)
          c.report(DiagnosticCode::InvalidQueryShape, origin, *macro == OracleSqlMacroKind::Table
              ? "a table SQL macro is only allowed in FROM"
              : "a scalar SQL macro cannot be used as a FROM row source");
      }
      if(call) {
        if (macro) call->oracleMut().macroExpansion = macro;
        if (macroFormals)
          *macroFormals = macro && !matched ? routine.parameters : nullptr;
        const auto kind = macro == OracleSqlMacroKind::Table ? RoutineKind::TableFunction :
            routine.procedure ? RoutineKind::Procedure : routine.kind;
        if(!matched) {
          call->routineKind=kind;call->routineVolatility=routine.volatility;
          call->extraMut().routineSchema=routine.schema;call->extraMut().routineType=sqlType;
          call->oracleMut().collectionValue=routine.oracleResultCollection;
        } else {
          if(!call->extraOrEmpty().routineType || !sqlType || *call->extraOrEmpty().routineType!=*sqlType)call->extraMut().routineType.reset();
          if(call->routineKind!=kind)call->routineKind=RoutineKind::Unknown;
          if(call->routineVolatility==FunctionVolatility::Unknown || routine.volatility==FunctionVolatility::Unknown)
            call->routineVolatility=FunctionVolatility::Unknown;
          else if(static_cast<int>(routine.volatility)>static_cast<int>(call->routineVolatility))call->routineVolatility=routine.volatility;
          if(call->extraOrEmpty().routineSchema!=routine.schema)call->extraMut().routineSchema.clear();
          if(call->oracleOrEmpty().collectionValue!=routine.oracleResultCollection)call->oracleMut().collectionValue.reset();
        }
        call->routineResolved=true;
      }
      if (!matched) {
        matched = true;
        result = type;
      } else if (result != type)
        result = ValueType::Unknown;
    };
    if (!procedure && c.options.extension == SqlExtension::DuckDb)
      if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
        if (const auto macro = script->duckDbMacro(names, name, rowSource)) {
          if (accepts(*macro)) merge(*macro);
          else c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
                        origin, matchingArity ? "named arguments do not match the DuckDB macro signature"
                                              : "argument count does not match the DuckDB macro signature");
          return result;
        }
    if (dialectSemanticTraits(c.dialect).isOracle) {
      for (const auto &routine : names.routines) {
        if (!oracleLocalRoutineMatches(routine, name)) continue;
        localName = true;
        if (names.environment == SemanticEnvironment::Sql) {
          c.report(DiagnosticCode::InvalidQueryShape, origin, "PL/SQL local subprogram cannot be invoked from SQL");
          return ValueType::Unknown;
        }
        if (routine.oracleRecordType && call && owner) {
          bindOracleRecordConstructor(*owner, *call, routine);
          merge(routine);
          return result;
        }
        if (routine.oracleAssociativeType && call) {
          call->oracleMut().associativeConstructor = routine.oracleAssociativeType;
          call->oracleMut().associativeIndex = routine.oracleAssociativeIndex;
          merge(routine);
          return result;
        }
        if ((routine.procedure == procedure || scalarModule(routine)) && accepts(routine)) merge(routine);
      }
      if (matched) return result;
      if (localName) {
        c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
            origin, matchingArity ? "named arguments do not match the local subprogram signature"
                                  : "no local subprogram overload accepts this invocation");
        return ValueType::Unknown;
      }
      if (call && !procedure && names.environment != SemanticEnvironment::Sql && c.options.extension == SqlExtension::None)
        if (auto systemCollection = oracleSystemCollection(name)) {
          call->oracleMut().collectionValue = std::move(systemCollection);
          call->routineKind = RoutineKind::Scalar;
          call->routineResolved = true;
          SqlType type;
          type.opaqueName = name;
          call->extraMut().routineType = std::make_shared<const SqlType>(std::move(type));
          return ValueType::Unknown;
        }
    }
    for (const auto &routine : names.routines) {
      if (routine.proceduralScope || name.empty() || name.size() > 3 ||
          (dialectSemanticTraits(c.dialect).isDb2 && name.size() == 1) ||
          (routine.procedure != procedure && !scalarModule(routine)))
        continue;
      const auto database = name.size() == 3 ? name[0] : names.database;
      const auto schema =
          name.size() > 1 ? name[name.size() - 2] : names.schema;
      const bool matches = routine.packageName.empty()
          ? routine.database == database && routine.schema == schema &&
                 relationEquals(routine.name, name.back())
          : oraclePackagedRoutineMatches(names, routine, name);
      if (!matches) continue;
      localName = true;
      if (accepts(routine)) merge(routine);
    }
    if (matched) {
      validateTableArguments();
      return result;
    }
    // A user-defined overload (for example substr(date, int, int))
    // cannot exclude a positional pg_catalog call of a different arity.
    // Snapshots often omit the system schema. Keep the expression on the
    // normal builtin semantic path instead of marking a catalog binding.
    const auto postgresBuiltin = [&]() -> std::optional<ValueType> {
      if (!postgresRoutineIdentities(c.dialect, c.options.extension) ||
          !call || procedure || rowSource || !named.empty() || matchingArity ||
          name.empty() || name.size() > 2 || (name.size() == 2 && name.front() != "pg_catalog"))
        return {};
      const bool quoted = name.size() <= call->nameQuoted.size() && call->nameQuoted[name.size() - 1];
      const auto op = builtinOperator(activeProfile(), {"pg_catalog", name.back()}, {false, quoted}, arguments);
      if (!op || op->nativeProfile != SqlExtension::None ||
          arguments < op->minArguments || arguments > op->maxArguments) return {};
      return op->fixedResult;
    };
    if (localName) {
      if (const auto builtin = postgresBuiltin()) return *builtin;
      if (outputMismatch) {
        reportOutputMismatch();
        return ValueType::Unknown;
      }
      c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount, origin,
               matchingArity ? "named arguments do not match the declared routine signature"
                             : "no declared routine overload accepts this argument count");
      return ValueType::Unknown;
    }
    const auto nativeFallback = [&]() -> std::optional<ValueType> {
      if (procedure || !call || c.options.extension == SqlExtension::None) return {};
      const auto builtin = builtinOperator(activeProfile(), name, call->nameQuoted, arguments);
      if (!builtin || builtin->nativeProfile == SqlExtension::None) return {};
      if (!dialectSemanticTraits(c.dialect).isPostgres || !builtin->nativeResult) return builtin->fixedResult;
      const bool catalogFirst = name.size() == 2 || postgresCatalogOperatorsFirst(names);
      if (catalogFirst &&
          arguments >= builtin->minArguments && arguments <= builtin->maxArguments) {
        if (builtin->nativeFormals && !named.empty()) {
          RoutineDefinition signature;
          signature.parameters = builtin->nativeFormals;
          if (!namedActualsMatch(signature, named)) {
            c.report(DiagnosticCode::RoutineArgumentName, origin,
                     "named arguments do not match the native " + builtin->name + " signature");
            return ValueType::Unknown;
          }
        }
        if (named.empty() || builtin->nativeFormals) {
          call->extraMut().routineSchema = "pg_catalog";
          call->extraMut().routineType = builtin->nativeResult;
          call->routineKind = builtin->kind;
          call->routineVolatility = builtin->volatility;
          call->routineResolved = true;
        }
      }
      return builtin->fixedResult;
    };
    if (!catalog || names.cockroachHistoricalRead)
      return nativeFallback().value_or(ValueType::Unknown);
    auto candidates = catalog->findRoutines(names, name, procedure);
    if (executedModule || damengModule) {
      for (auto &routine : catalog->findRoutines(names, name, false))
        if (scalarModule(routine)) candidates.push_back(std::move(routine));
    }
    if (candidates.empty()) {
      if (const auto builtin = nativeFallback()) return *builtin;
      if (const auto builtin = postgresBuiltin()) return *builtin;
      // Synonyms, system modules and remote targets may be absent from the local SQL Server catalog.
      if (!executedModule && catalog->routineLookupComplete(names, name, procedure) &&
          (!damengModule || catalog->routineLookupComplete(names, name, false)))
        c.report(DiagnosticCode::UnknownRoutine, origin,
                 "routine not found in current metadata snapshot");
      return ValueType::Unknown;
    }
    if (postgresRoutineIdentities(c.dialect, c.options.extension) &&
        !procedure && !rowSource && owner && call && named.empty() && arguments == call->operands.size()) {
      if (const auto *exact = postgresExactScalar(candidates, *owner, *call)) {
        merge(*exact);
        return result;
      }
    }
    // SQLite resolves a matching fixed-arity overload before a variadic one
    // (e.g. one-argument aggregate max versus multi-argument scalar max).
    // Other dialects also need argument type resolution; do not guess from
    // counts alone there and hide an ambiguous aggregate/scalar category.
    const bool fixedSqlite=dialectSemanticTraits(names.dialect).isSqlite &&
      std::any_of(candidates.begin(),candidates.end(),[&](const auto &candidate){
        return !candidate.variadic && arguments>=candidate.minArguments && arguments<=candidate.maxArguments;
      });
    // A fixed zero-argument pg_catalog window function wins over a
    // variadic signature from that same schema (e.g. RANK's hypothetical
    // aggregate overload). There are no argument types to disambiguate.
    const bool pgFixedWindow=dialectSemanticTraits(names.dialect).isPostgres && !arguments &&
      std::any_of(candidates.begin(),candidates.end(),[](const auto &candidate) {
        return candidate.schema=="pg_catalog" && !candidate.variadic &&
               !candidate.maxArguments && candidate.kind==RoutineKind::Window;
      });
    for (const auto &candidate : candidates)
      if ((!fixedSqlite || !candidate.variadic) &&
          !(pgFixedWindow && candidate.schema=="pg_catalog" && candidate.variadic) && accepts(candidate))
        merge(candidate);
    if (matched) {
      validateTableArguments();
      return result;
    }
    if (outputMismatch) {
      reportOutputMismatch();
      return ValueType::Unknown;
    }
    if (const auto builtin = postgresBuiltin()) return *builtin;
    // A visible overload is not proof that another schema on a script
    // search path cannot supply the missing arity or named arguments.
    if (dialectSemanticTraits(names.dialect).isPostgres && name.size() == 1 &&
        (names.postgresSearchPath || names.postgresSearchPathUnknown) &&
        !catalog->routineLookupComplete(names, name, procedure))
      return ValueType::Unknown;
    c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount, origin,
             matchingArity ? "named arguments do not match a visible routine signature"
                           : "no cached routine overload accepts this argument count");
    return ValueType::Unknown;
  }

auto Lowering::bindAlias(ModelSelect &m, ModelExpression &expression,
                 const Visible &visible, std::shared_ptr<const Shape> shape,
                 bool inputFirst, bool groupInputOnly) -> bool {
    if (expression.kind != ExprKind::Name || expression.name.size() != 1 || expression.dialectOrEmpty().exasolLocalAlias ||
        (expression.localSymbol &&
         m.context.localPolicy == LocalNamePolicy::PreferLocals))
      return false;
    if (inputFirst) {
      const auto input = lookup(Frame{&m, visible, shape}, expression);
      if (!input.complete)
        return false;
      if (!input.bindings.empty()) {
        if (!groupInputOnly)
          return false;
        for (auto id : m.groupBy) {
          const auto &group = m.expressions.at(id);
          if (group.binding &&
              std::any_of(input.bindings.begin(), input.bindings.end(),
                          [&](const auto &candidate) {
                            return candidate.table == group.binding->table &&
                                   candidate.column == group.binding->column;
                          }))
            return false;
        }
      }
    }
    const std::vector<std::string> *implicit = nullptr;
    if (dialectSemanticTraits(activeProfile()).isNativePostgres) {
      auto [it, inserted] = postgresTargetLabels.try_emplace(m.id);
      if (inserted)
        it->second = postgresExpressionLabels(m, c.options.postgresAtLeast(14), [&] { checkStop(c); });
      implicit = &it->second;
    }
    std::size_t matches = 0;
    for (std::size_t index = 0; index < m.projections.size(); ++index) {
      if ((index & 63u) == 0) checkStop(c);
      const auto &p = m.projections[index];
      if (p.compositeFields) {
        const auto &fields = p.compositeFields->columns;
        for (std::size_t field = 0; field < fields.size(); ++field)
          if (columnEquals(fields[field].name, expression.name.front())) {
            ++matches;
            expression.outputColumn = index;
            expression.extraMut().expandedOutputField = std::uint32_t(field + 1);
            expression.type = fields[field].type;
          }
      } else {
        const auto &label = implicit && p.alias.empty() ? implicit->at(index) : p.alias;
        if (label.empty() || !columnEquals(label, expression.name[0])) continue;
        if (implicit && matches == 1 && expression.outputColumn && !expression.extraOrEmpty().expandedOutputField &&
            postgresSameTarget(m, *expression.outputColumn, index)) continue;
        ++matches;
        expression.outputColumn = index;
        if (expression.extraOrEmpty().expandedOutputField)
          expression.extraMut().expandedOutputField = 0;
        expression.type = m.expressions[p.expression].type;
      }
    }
    if (matches > 1)
      c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
               "ambiguous output alias");
    return matches > 0;
  }

auto Lowering::bindOracleMacroRelation(const ModelExpression &operand, const Ctes &ctes) -> std::shared_ptr<const TableDefinition> {
    if (operand.name.size() == 1) {
      if (const auto *cte = ctes.find(cteKey(operand.name.front()))) {
        if (cte->query && cte->hasRows) return cte->table;
        c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                 "SQL macro table descriptor requires a visible CTE that returns rows");
        return {};
      }
    }
    if (!catalog) return {};
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog)) {
      auto resolved = script->resolveOracleRelation(names, operand.name);
      if (resolved.table) {
        chargeColumns(resolved.table->columns.size());
        return std::make_shared<const TableDefinition>(std::move(*resolved.table));
      }
      using Resolution = OracleSynonymResolution;
      if (resolved.synonym == Resolution::Resolved || resolved.synonym == Resolution::Provisional ||
          resolved.synonym == Resolution::Unresolved || resolved.synonym == Resolution::Remote) return {};
      if (resolved.synonym == Resolution::Broken || resolved.synonym == Resolution::Cycle ||
          resolved.synonym == Resolution::DepthLimit) {
        c.report(DiagnosticCode::UnknownTable, operand.origin, "cannot resolve synonym used as a SQL macro table descriptor");
        return {};
      }
    } else if (auto definition = catalog->findTable(names, operand.name)) {
      chargeColumns(definition->columns.size());
      return std::make_shared<const TableDefinition>(std::move(*definition));
    }
    if (catalog->tableLookupComplete(names, operand.name))
      c.report(DiagnosticCode::UnknownTable, operand.origin, "table not found for SQL macro table descriptor");
    return {};
  }

void Lowering::bindOracleMacroOperands(ModelSelect &query, const ModelExpression &call,
                               const std::vector<RoutineFormalParameter> &formals, const Ctes &ctes) {
    using Kind = OracleMacroOperandKind;
    if (std::none_of(formals.begin(), formals.end(), [](const auto &formal) {
          return formal.oracleMacroOperand != Kind::Scalar;
        })) return;
    std::unordered_map<std::string_view, std::size_t> byName;
    for (std::size_t i = 0; i < call.operands.size(); ++i) {
      checkStop(c);
      const auto &argument = query.expressions.at(call.operands[i]);
      const bool named = argument.kind == ExprKind::NamedArgument;
      auto position = i;
      if (named) {
        if (byName.empty())
          for (std::size_t index = 0; index < formals.size(); ++index)
            byName.emplace(formals[index].name, index);
        const auto found = byName.find(argument.name.front());
        if (found == byName.end()) continue;
        position = found->second;
      }
      if (position >= formals.size()) continue;
      auto &operand = named ? query.expressions.at(argument.operands.front()) : query.expressions.at(call.operands[i]);
      const auto kind = formals[position].oracleMacroOperand;
      if (kind == Kind::Relation) {
        if (operand.kind != ExprKind::Name || operand.name.empty() || operand.name.size() > 2) {
          c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                   "DBMS_TF.TABLE_T requires a table, view, synonym or CTE name");
          continue;
        }
        operand.oracleMut().macroOperand = std::make_shared<const OracleMacroOperand>(
            OracleMacroOperand{kind, bindOracleMacroRelation(operand, ctes)});
      } else if (kind == Kind::ColumnNames) {
        // The macro decides how to use these names. The native database allows
        // descriptors to contain names absent from a particular input table.
        operand.oracleMut().macroOperand = std::make_shared<const OracleMacroOperand>(OracleMacroOperand{kind, {}});
        const bool valid = operand.kind == ExprKind::Call && operand.name.size() == 1 &&
            operand.name.front() == "COLUMNS" && (operand.nameQuoted.empty() || !operand.nameQuoted.front()) &&
            !operand.operands.empty() && !operand.distinct && !operand.extraOrEmpty().withinGroup &&
            std::all_of(operand.operands.begin(), operand.operands.end(), [&](auto id) {
              const auto &name = query.expressions.at(id);
              return name.kind == ExprKind::Name && name.name.size() == 1;
            });
        if (!valid)
          c.report(DiagnosticCode::InvalidQueryShape, operand.origin,
                   "DBMS_TF.COLUMNS_T requires COLUMNS with one or more unqualified identifiers");
      }
    }
  }

auto Lowering::bindSqliteBooleanName(ModelSelect &m, ModelExpression &e, const Visible &visible,
                             const Frames &outer, const std::shared_ptr<const Shape> &shape) -> bool {
    if (!dialectSemanticTraits(c.dialect).isSqlite || e.kind != ExprKind::Boolean)
      return false;
    if (e.extraOrEmpty().unresolvedBooleanName)
      e.extraMut().unresolvedBooleanName = false;
    e.type = ValueType::Boolean;
    auto candidate = e;
    candidate.kind = ExprKind::Name;
    candidate.name = {e.value};
    candidate.value.clear();
    candidate.type = ValueType::Unknown;
    const auto inspect = [&](const Frame &frame) {
      const auto found = lookup(frame, candidate);
      if (!found.complete) {
        e.extraMut().unresolvedBooleanName = true;
        e.type = ValueType::Unknown;
        return true;
      }
      if (found.bindings.empty()) return false;
      e = std::move(candidate);
      bindName(m, e, visible, outer, shape);
      return true;
    };
    if (inspect(Frame{&m, visible, shape})) return true;
    for (auto it = outer.rbegin(); it != outer.rend(); ++it)
      if (inspect(*it)) return true;
    return false;
  }

void Lowering::setPostgresComposite(ModelExpression &expression, std::shared_ptr<const TableDefinition> shape,
                            SqlType type) {
    if (!shape) return;
    type.nullability = Nullability::Unknown; // The inference pass still owns expression nullability.
    try {
      const bool array = type.arrayDimensions != 0;
      expression.sqlType = c.model.types.intern(std::move(type), c.options.limits.types);
      expression.postgresMut().compositeResult = std::move(shape);
      expression.postgresMut().compositeArray = array;
    } catch (const std::length_error &error) {
      limit(error.what());
    } catch (const std::invalid_argument &) {
      // Optional catalog facts outside the compiler's type domain stay unknown.
    }
  }

void Lowering::bindPostgresCompositeExpression(ModelSelect &query, ModelExpression &expression) {
    if (expression.operands.empty()) return;
    const auto &input = query.expressions.at(expression.operands.front());
    if (expression.kind == ExprKind::PostgresCompositeField) {
      if (const auto *shape = postgresCompositeDefinition(c.model, input, c.options, &query)) {
        const auto field = std::find_if(shape->columns.begin(), shape->columns.end(),
                                        [&](const auto &column) { return column.name == expression.name.front(); });
        if (field != shape->columns.end()) bindPostgresCompositeType(expression, field->sqlType.get());
      }
    } else if (expression.kind == ExprKind::Subscript) {
      if (!input.postgresOrEmpty().compositeArray || !input.sqlType) return;
      auto type = c.model.types.get(input.sqlType);
      if (std::all_of(expression.value.begin(), expression.value.end(),
                      [](char axis) { return axis == char(SubscriptKind::Index); }))
        type.arrayDimensions = 0;
      setPostgresComposite(expression, input.postgresOrEmpty().compositeResult, std::move(type));
    } else {
      const ModelExpression *element = nullptr;
      for (const auto id : expression.operands) {
        const auto &value = query.expressions.at(id);
        if (value.kind == ExprKind::Null) continue;
        if (!value.postgresOrEmpty().compositeResult || !value.sqlType ||
            (element && element->postgresOrEmpty().compositeResult != value.postgresOrEmpty().compositeResult)) return;
        element = &value;
      }
      if (element) {
        auto type = c.model.types.get(element->sqlType);
        type.arrayDimensions = 1;
        setPostgresComposite(expression, element->postgresOrEmpty().compositeResult, std::move(type));
      }
    }
  }

void Lowering::prepareSqlServerMethodType(const ModelSelect &query, ModelExpression &expression) {
    SqlType type;
    if (expression.castType && sqlServerMethodOwner(expression.castType->name)) {
      const auto declared = resolveDeclaredType(*expression.castType, activeProfile(), TypeUse::Cast);
      if (!declared.error.empty()) return;
      type = declared.type;
    } else if (expression.kind == ExprKind::SqlServerTypeMethod) {
      const bool scoped = expression.value == "::";
      const auto owner = scoped ? sqlServerMethodOwner(expression.name, true) : sqlServerMethodOwner(
          c.model.types.get(query.expressions.at(expression.operands.front()).sqlType).opaqueName);
      if (!owner) return;
      const auto *method = sqlServerTypeMethod(*owner, expression.name.back(), scoped);
      if (!method || expression.operands.size() != method->arity + (scoped ? 0u : 1u)) return;
      if (method->result == SqlServerMethodResult::LiteralType) return;
      type = sqlServerFixedMethodType(*method);
    } else {
      return;
    }
    try {
      expression.type = valueCategory(type);
      expression.sqlType = c.model.types.intern(std::move(type), c.options.limits.types);
    } catch (const std::length_error &error) {
      limit(error.what());
    }
  }

auto Lowering::sqlServerReceiverColumn(const Frame &frame, const ModelExpression &receiver,
                                                   const Frames &outer) const -> SqlServerReceiverColumn {
    SqlServerReceiverColumn result;
    const auto inspect = [&](const Frame &scope) {
      const auto found = lookup(scope, receiver);
      if (receiver.name.size() > 1 && !found.qualifier) return false;
      if (!found.complete) return true;
      for (const auto &binding : found.bindings) {
        const auto &column = scope.query->tables.at(binding.table).definition->columns.at(binding.column);
        const auto owner = column.sqlType ? sqlServerMethodOwner(column.sqlType->opaqueName) : std::nullopt;
        if (owner || found.bindings.size() == 1) {
          result = {&column, binding, owner, found.bindings.size() > 1};
        }
      }
      return found.qualifier || !found.bindings.empty();
    };
    if (!inspect(frame))
      for (auto it = outer.rbegin(); it != outer.rend(); ++it)
        if (inspect(*it)) break;
    return result;
  }

void Lowering::bindSqlServerXmlRowReceiver(ModelSelect &query, const ModelTable &table,
                                  ModelSqlServerTableFunction &function, const ModelTable &syntax,
                                  const std::shared_ptr<const Shape> &shape, const Frames &outer) {
    ModelExpression receiver;
    receiver.kind = ExprKind::Name;
    receiver.origin = function.receiverOrigin.end ? function.receiverOrigin : syntax.sourceNameOrigin;
    receiver.name.assign(table.name.begin(), std::prev(table.name.end()));
    receiver.nameQuoted.resize(receiver.name.size());
    if (!receiver.nameQuoted.empty()) receiver.nameQuoted.front() = syntax.nameFrontQuoted;
    const auto column = sqlServerReceiverColumn({&query, function.argumentTables, shape}, receiver, outer);
    if (column.ambiguous && column.owner == SqlServerMethodOwner::Xml) {
      c.report(DiagnosticCode::AmbiguousColumn, receiver.origin, "ambiguous XML nodes method receiver column");
      return;
    }
    const bool routine = catalog && !catalog->findRoutines(names, table.name, false).empty();
    if (column.owner != SqlServerMethodOwner::Xml) {
      if (routine) return;
      if (column.definition && receiver.name.size() > 1 && column.definition->type != ValueType::Unknown)
        c.report(DiagnosticCode::InvalidQueryShape, receiver.origin, "the nodes method requires an XML receiver");
      else if (!query.tables.empty()) {
        Visible preceding;
        for (std::size_t i = 0; i < query.tables.size(); ++i) preceding.push_back(i);
        const auto available = sqlServerReceiverColumn({&query, preceding, shapeForTables(query, preceding)}, receiver, {});
        if (available.owner == SqlServerMethodOwner::Xml)
          c.report(DiagnosticCode::InvalidQueryShape, receiver.origin,
                   "the XML nodes receiver column must be visible in the APPLY input");
      }
      return;
    }
    if (syntax.name.back() != "nodes") {
      if (!routine)
        c.report(DiagnosticCode::UnknownRoutine, syntax.sourceNameOrigin,
                 "XML table method nodes is case-sensitive");
      return;
    }
    if (routine) {
      c.report(DiagnosticCode::InvalidQueryShape, syntax.sourceRange,
               "ambiguous SQL Server row source matches both an XML nodes method and a user-defined function");
      return;
    }
    if (query.expressions.size() >= c.options.limits.nodes)
      limit("SQL Server XML row source expression limit exceeded");
    receiver.binding = column.binding;
    receiver.type = column.definition->type;
    try {
      receiver.sqlType = c.model.types.intern(*column.definition->sqlType, c.options.limits.types);
    } catch (const std::length_error &error) {
      limit(error.what());
    }
    function.kind = SqlServerRowFunction::XmlNodes;
    function.xmlReceiver = static_cast<ExprId>(query.expressions.size());
    query.expressions.push_back(std::move(receiver));
  }

auto Lowering::bindSqlServerColumnMethod(ModelSelect &query, ExprId id, SourceRange origin, const Visible &visible,
                                 const Frames &outer, const std::shared_ptr<const Shape> &shape) -> bool {
    auto &call = query.expressions[id];
    if (call.kind != ExprKind::Call) return false;
    ModelExpression receiver;
    receiver.kind = ExprKind::Name;
    receiver.origin = origin;
    receiver.name.assign(call.name.begin(), std::prev(call.name.end()));
    receiver.nameQuoted.assign(call.nameQuoted.begin(), std::prev(call.nameQuoted.end()));
    const bool qualified = receiver.name.size() > 1;
    const auto column = sqlServerReceiverColumn({&query, visible, shape}, receiver, outer);
    if (!column.definition) return false;
    if (!column.owner && (!qualified || column.definition->type == ValueType::Unknown ||
        std::none_of(sqlServerTypeMethods.begin(), sqlServerTypeMethods.end(), [&](const auto &method) {
          return !method.staticMethod && method.name == call.name.back();
        }))) return false;
    receiver.binding = column.binding;
    if (column.ambiguous) {
      c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous SQL Server method receiver column");
      return true;
    }
    const auto routines = catalog ? catalog->findRoutines(names, call.name, false) : std::vector<RoutineDefinition>{};
    if (!routines.empty()) {
      const auto *method = column.owner ? sqlServerTypeMethod(*column.owner, call.name.back(), false) : nullptr;
      if (!method || method->arity != call.argumentCount()) return false;
      c.report(DiagnosticCode::InvalidQueryShape, call.origin,
               "ambiguous SQL Server invocation matches both a column method and a user-defined function");
      return true;
    }
    if (call.distinct || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup || call.extraOrEmpty().aggregateInputOrder) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin,
               "SQL Server column methods do not accept aggregate or window clauses");
      return true;
    }
    if (query.expressions.size() >= c.options.limits.nodes)
      limit("SQL Server column method expression limit exceeded");
    receiver.type = column.definition->type;
    if (column.definition->sqlType)
      try {
        receiver.sqlType = c.model.types.intern(*column.definition->sqlType, c.options.limits.types);
      } catch (const std::length_error &error) {
        limit(error.what());
      }
    const auto receiverId = static_cast<ExprId>(query.expressions.size());
    call.kind = ExprKind::SqlServerTypeMethod;
    call.value = "column";
    call.name.erase(call.name.begin(), std::prev(call.name.end()));
    call.nameQuoted.erase(call.nameQuoted.begin(), std::prev(call.nameQuoted.end()));
    call.operands.insert(call.operands.begin(), receiverId);
    query.expressions.push_back(std::move(receiver));
    prepareSqlServerMethodType(query, query.expressions.at(id));
    return true;
  }

void Lowering::bindDb2OrderOf(const ModelSelect &query, ModelExpression &expression, const Visible &visible) {
    // Unlike RRN, a table designator used for ordering cannot correlate to
    // an outer SELECT. Nor does a projection alias introduce a row source.
    std::optional<RowBinding> match;
    for (const auto table : visible) {
      checkStop(c);
      const auto &relation = query.tables.at(table);
      if (relation.pseudo || (!relation.alias.empty() && expression.name.size() != 1) ||
          !matchesTable(query, table, expression.name)) continue;
      if (match) {
        c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                 "Db2 ORDER OF matches more than one source in the current FROM clause");
        return;
      }
      match = RowBinding{table, query.id};
    }
    if (!match) {
      c.report(DiagnosticCode::UnknownTable, expression.origin,
               "Db2 ORDER OF must name a source in the current FROM clause");
      return;
    }
    expression.extraMut().rowBinding = match;
  }

void Lowering::bindDb2iRecordNumber(ModelSelect &query, ModelExpression &expression,
                           const Visible &visible, const Frames &outer) {
    if (c.options.extension == SqlExtension::Db2ForISystem && expression.name.size() != 1) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Db2 for i system naming requires an unqualified RRN table designator");
      return;
    }
    const auto match = [&](const ModelSelect &owner, const Visible &relations) {
      for (const auto table : relations) {
        if (!matchesTable(owner, table, expression.name)) continue;
        if (expression.extraOrEmpty().rowBinding) {
          expression.extraMut().rowBinding.reset();
          c.report(DiagnosticCode::AmbiguousColumn, expression.origin,
                   "Db2 for i RRN table designator matches multiple row sources");
          return true;
        }
        expression.extraMut().rowBinding = RowBinding{table, owner.id};
      }
      return expression.extraOrEmpty().rowBinding.has_value();
    };
    if (match(query, visible)) return;
    for (auto scope = outer.rbegin(); scope != outer.rend(); ++scope)
      if (match(*scope->query, scope->visible)) return;
    c.report(DiagnosticCode::UnknownTable, expression.origin,
             "Db2 for i RRN argument is not a visible table designator");
  }

void Lowering::bind(ModelSelect &m, ExprId root, const Visible &visible,
            bool outputAlias, const Ctes &ctes, const Frames &outer,
            PendingExpressions &pending,
            std::shared_ptr<const Shape> shape, std::size_t expectedColumns,
            bool inputFirst, bool nestedAliases,
            bool groupInputOnly, bool postgresGeneration,
            bool rowSourceCall, bool oracleOutputDestination) {
    if (!root)
      return;
    checkStop(c);
    if (outputAlias && bindAlias(m, m.expressions[root], visible, shape,
                                 inputFirst, groupInputOnly))
      return;
    struct BindingWork {
      ExprId expression;
      bool oracleProceduralIndex = false;
      bool oracleReturningColumn = false;
    };
    std::vector<BindingWork> work{{root}};
    std::vector<ExprId> postgresCalls;
    std::vector<ExprId> compositeWork;
    std::vector<ExprId> oracleAccess;
    const bool postgresTypes = catalog && hasFeatureGrammar(activeProfile(), SqlFeature::PostgresUserTypes);
    std::size_t visits = 0;
    while (!work.empty()) {
      if ((visits++ & 255u) == 0)
        checkStop(c);
      const auto [id, proceduralIndex, returningColumn] = work.back();
      work.pop_back();
      if (m.expressions[id].oracleOrEmpty().macroOperand || m.expressions[id].dialectOrEmpty().exasolLocalAlias) continue;
      if (!proceduralIndex && outputAlias && nestedAliases &&
          bindAlias(m, m.expressions[id], visible, shape, inputFirst, groupInputOnly))
        continue;
      const auto receiver = pending.sqlServerReceivers.find(id);
      const bool columnMethod = receiver != pending.sqlServerReceivers.end() &&
          (!rowSourceCall || id != root) && bindSqlServerColumnMethod(m, id, receiver->second, visible, outer, shape);
      auto &e = m.expressions[id];
      if (e.kind == ExprKind::Db2OrderOf) {
        bindDb2OrderOf(m, e, visible);
        continue;
      }
      if (e.kind == ExprKind::Db2iRelativeRecordNumber) {
        bindDb2iRecordNumber(m, e, visible, outer);
        continue;
      }
      if (returningColumn) {
        // OLD/NEW qualify a SQL column, including one in a correlated
        // subquery. A lexical PL/SQL variable cannot provide a row version.
        e.localSymbol = 0;
        if (auto *extra = e.ext.get()) {
          extra->localRecord.reset();
          extra->localRecordMember = false;
          extra->localRecordMembers = 0;
        }
        e.type = ValueType::Unknown;
      }
      const bool collectionSubscript = e.kind == ExprKind::Call && !e.oracleOrEmpty().listAgg &&
          bindOracleCollectionSubscript(m, e, proceduralIndex || oracleOutputDestination);
      if (!collectionSubscript) bindOracleExceptionStatus(m, e);
      const auto boundReceiver = e.kind == ExprKind::SqlServerTypeMethod && e.value == "column" ? 1 : 0;
      const bool nestedIndex = e.kind == ExprKind::OracleNestedCollectionElement;
      for (std::size_t i = boundReceiver; i < e.operands.size(); ++i)
        work.push_back({e.operands[i], !returningColumn &&
                        (proceduralIndex || collectionSubscript || (nestedIndex && i == 1)),
                        e.kind == ExprKind::OracleReturningColumn});
      if (nestedIndex || e.kind == ExprKind::OracleRecordField) oracleAccess.push_back(id);
      if (postgresTypes && (e.kind == ExprKind::PostgresCompositeField || e.kind == ExprKind::Subscript ||
                            e.kind == ExprKind::ArrayConstructor))
        compositeWork.push_back(id);
      if (e.duckDbOrEmpty().lambdaSymbol && e.name.size() > 1) {
        const auto qualifies = [&](const Frame &frame) {
          const auto match = lookup(frame, e);
          return match.qualifier && (!match.complete || !match.bindings.empty());
        };
        if (qualifies({&m, visible, shape}) || std::any_of(outer.begin(), outer.end(), qualifies))
          e.duckDbMut().lambdaSymbol = 0;
        else if (e.clickHouseOrEmpty().nameRanges)
          e.clickHouseMut().tupleColumnParts = 1;
      }
      const auto nested = pending.queries.find(id);
      if (nested != pending.queries.end()) {
        const auto astId = nested->second;
        pending.queries.erase(nested);
        auto frames = outer;
        frames.push_back({&m, visible, shape});
        e.query = run(parsed.query(astId), ctes, std::move(frames));
        if (dialectSemanticTraits(c.dialect).isMySqlFamily && (e.kind == ExprKind::In || e.kind == ExprKind::Quantified)) {
          if (const auto limit = directLimitCountRange(c, parsed, astId, findCstStatementByRange(c, parsed.query(astId).origin)))
            c.report(DiagnosticCode::InvalidQueryShape, *limit,
                     "MySQL-family IN/ALL/ANY/SOME subqueries do not allow a direct LIMIT");
        }
        auto result = output(c.model.queries[e.query - 1]);
        if (e.kind == ExprKind::OracleIteratorQuery) {
          std::set<std::string_view> fieldNames;
          for (const auto &field : result.columns) {
            checkStop(c);
            if (!field.name.empty() && !fieldNames.insert(field.name).second)
              c.report(DiagnosticCode::DuplicateAlias, e.origin,
                       "cursor SELECT requires distinct field names: " + field.name);
          }
          e.oracleMut().iteratorRow = std::make_shared<const TableDefinition>(std::move(result));
          continue;
        }
        std::size_t arity=id==root?expectedColumns:1;
        if (e.kind==ExprKind::ArrayConstructor) arity=1;
        else if ((e.kind==ExprKind::In || e.kind==ExprKind::Quantified) && !e.operands.empty() &&
                 m.expressions[e.operands.front()].kind==ExprKind::Row)
          arity=m.expressions[e.operands.front()].operands.size();
        if (e.kind == ExprKind::CubridCollection) continue;
        const bool valueTable = c.model.queries.at(e.query - 1).ext().googleSqlValueTable != nullptr;
        if (!dialectSemanticTraits(c.dialect).isCouchbaseSql && e.kind != ExprKind::Exists &&
            (valueTable ? arity != 1 : result.arityKnown && result.columns.size() != arity))
          c.report(DiagnosticCode::InvalidQueryShape,e.origin,e.kind==ExprKind::ArrayConstructor?
                   "ARRAY subquery must return one column":"scalar/IN subquery must return one column");
        if (e.kind == ExprKind::Subquery && dialectSemanticTraits(activeProfile()).isNativePostgres &&
            result.arityKnown && result.columns.size() == 1 && !result.columns.front().name.empty())
          m.mutExt().postgresScalarLabels.emplace(e.query, result.columns.front().name);
        if (!valueTable && result.columns.size() == 1) {
          if (e.kind == ExprKind::Subquery && !dialectSemanticTraits(c.dialect).isCouchbaseSql) e.type = result.columns[0].type;
          if (postgresTypes && (e.kind == ExprKind::Subquery || e.kind == ExprKind::ArrayConstructor))
            bindPostgresCompositeType(e, result.columns[0].sqlType.get(), e.kind == ExprKind::ArrayConstructor);
        }
      }
      const bool collectionMember =
          collectionSubscript ||
          ((e.kind == ExprKind::Name || e.kind == ExprKind::Call) && bindOracleCollectionMethod(m, e, visible, outer));
      if (e.postgresOrEmpty().json) {
        if (e.castType) e.type = typeCategory(e.castType->name, c.dialect);
        else if (e.postgresOrEmpty().json->function == PostgresJsonFunction::Exists) e.type = ValueType::Boolean;
        else if (e.postgresOrEmpty().json->function == PostgresJsonFunction::Value) e.type = ValueType::String;
      } else if (e.sqlServerOrEmpty().triggerTest) {
        const auto &test = *e.sqlServerOrEmpty().triggerTest;
        e.type = test.column ? ValueType::Boolean : ValueType::Binary;
        e.routineKind = RoutineKind::Scalar;
        e.routineResolved = true;
        if (!names.sqlServerTriggerTable) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "UPDATE(column) and COLUMNS_UPDATED() require a SQL Server DML trigger");
        } else if (test.column) {
          const auto &subject = *names.sqlServerTriggerTable;
          std::optional<std::size_t> match;
          for (std::size_t i = 0; i < subject.columns.size(); ++i) {
            if ((i & 255u) == 0) checkStop(c);
            if (columnEquals(subject.columns[i].name, *test.column)) {
              match = i;
              break;
            }
          }
          if (match) {
            if (subject.columns[*match].sqlServerComputed)
              c.report(DiagnosticCode::InvalidQueryShape, test.columnOrigin,
                       "UPDATE(column) cannot reference a computed SQL Server column");
            auto bound = std::make_shared<SqlServerTriggerTest>(test);
            bound->subjectColumn = match;
            e.sqlServerMut().triggerTest = std::move(bound);
          } else if (subject.complete) {
            c.report(DiagnosticCode::UnknownColumn, test.columnOrigin,
                     "column not found on the SQL Server trigger subject: " + *test.column);
          }
        }
      } else if (e.sqlServerOrEmpty().fullText) {
        e.type = ValueType::Boolean;
      } else if (e.mysqlOrEmpty().fullText) {
        e.type = ValueType::Decimal;
        e.routineKind = RoutineKind::Scalar;
        e.routineResolved = true;
      } else if (c.options.extension == SqlExtension::DuckDb && e.kind == ExprKind::Call &&
                 duckDbLambdaFunction(e.name)) {
        e.routineKind = RoutineKind::Scalar;
        e.routineResolved = true;
      } else if (e.kind == ExprKind::Call && !columnMethod && e.value != "KEYWORD" && !e.postgresOrEmpty().openGaussIncomingValue && !e.dialectOrEmpty().h2IncomingValue &&
                 !e.oracleOrEmpty().listAgg && !e.mysqlOrEmpty().groupConcat && !e.duckDbOrEmpty().columns &&
                 !collectionMember) {
        std::shared_ptr<const std::vector<RoutineFormalParameter>> macroFormals;
        // Column operands have not been bound yet. Delay the single
        // routine lookup until their descriptors are available.
        if (catalog && postgresRoutineIdentities(c.dialect, c.options.extension) &&
            !(rowSourceCall && id == root) && std::any_of(e.operands.begin(), e.operands.end(),
                [&](ExprId arg) { return m.expressions.at(arg).kind == ExprKind::Name; })) {
          postgresCalls.push_back(id);
        } else {
          e.type = validateRoutine(e.name, e.argumentCount(), false, e.origin, &e, namedActuals(m, e.operands),
                                   false, &m, rowSourceCall && id == root,
                                   dialectSemanticTraits(c.dialect).isOracle ? &macroFormals : nullptr);
        }
        if (e.sqlServerOrEmpty().jsonClause && e.castType)
          e.type = valueCategory(resolveDeclaredType(*e.castType, referenceEngineDialect(CoreReferenceEngine::SqlServer), TypeUse::Cast).type);
        if (macroFormals) bindOracleMacroOperands(m, e, *macroFormals, ctes);
      }
      // VACUUM's own expression scope has no source tables. Preserve SQLite's
      // optional double-quoted string fallback without changing its spelling.
      const bool quotedFilename = m.ext().sqliteMaintenance && e.kind == ExprKind::Name && e.name.size() == 1 &&
          c.source.slice(e.origin).substr(0, 1) == "\"";
      if (c.options.extension == SqlExtension::ClickHouse && !e.duckDbOrEmpty().lambdaSymbol &&
          e.kind == ExprKind::Name && !e.name.empty()) {
        const auto scalar = ctes.findScalar(e.name.front(), e.origin.begin);
        if (scalar.scope) {
          // A real relation qualifier must stay visible when a scalar WITH
          // alias happens to have the same spelling.
          bool relation = false;
          if (e.name.size() > 1 && !visible.empty()) {
            // A path may continue beyond db.table.column. Only compare
            // actual relation prefixes, once per length, across all tables.
            std::vector<std::string> prefix;
            for (std::size_t i = 0; !relation && i < 3 && i + 1 < e.name.size(); ++i) {
              prefix.push_back(e.name[i]);
              relation = std::any_of(visible.begin(), visible.end(), [&](auto table) {
                return matchesTable(m, table, prefix);
              });
            }
          }
          if (!relation) {
            e.clickHouseMut().scalar = scalar;
            if (e.name.size() > 1) e.clickHouseMut().tupleColumnParts = 1;
            continue;
          }
        }
      }
      if (proceduralIndex && !returningColumn && e.kind == ExprKind::Name && !collectionMember) {
        // The SQL compiler delegates the subscript expression to PL/SQL.
        // Even an identically named SQL column cannot stand in for a local.
        e.oracleMut().proceduralIndex = true;
        if (!e.localSymbol && !e.oracleOrEmpty().iteratorSymbol && (e.name.size() == 1 || (e.extraOrEmpty().localRecord && e.extraOrEmpty().localRecord->complete)))
          c.report(DiagnosticCode::UnknownColumn, e.origin,
                   "undeclared PL/SQL subscript identifier: " + e.name.back());
      } else if (!quotedFilename && !collectionMember && !bindSqliteBooleanName(m, e, visible, outer, shape) &&
          !(postgresGeneration && m.ddl && !postgresGenerationSystemColumn(*m.ddl, e).empty()) &&
          (e.kind == ExprKind::Name || e.kind == ExprKind::Star)) {
        DorisPath path;
        if (!pending.dorisPaths.empty()) {
          const auto entry = pending.dorisPaths.find(id);
          if (entry != pending.dorisPaths.end()) path.syntax = &entry->second;
        }
        bindName(m, e, visible, outer, shape, returningColumn, path.syntax ? &path : nullptr);
        if (!postgresPaginationScopes.empty()) {
          // The direct expression walk does not descend into a different
          // query's expression arena. Check correlated reads here.
          const auto forbidden = [&](const auto &ref) {
            return ref.scope != m.id && postgresPaginationScopes.count(ref.scope);
          };
          if ((e.binding && forbidden(*e.binding)) || (e.extraOrEmpty().rowBinding && forbidden(*e.extraOrEmpty().rowBinding)) ||
              std::any_of(e.extraOrEmpty().coalescedBindings.begin(), e.extraOrEmpty().coalescedBindings.end(), forbidden))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "PostgreSQL pagination subquery cannot read the row being limited");
        }
        if (path.receiverParts) {
          lowerDorisPath(m, id, path);
          continue; // Appending receiver/key nodes may have invalidated e.
        }
      }
      if (postgresTypes && e.binding) {
        const auto &binding = *e.binding;
        const ModelSelect *owner = &m;
        if (binding.scope != m.id) {
          const auto frame = std::find_if(outer.rbegin(), outer.rend(), [&](const auto &entry) {
            return entry.query->id == binding.scope;
          });
          owner = frame == outer.rend() ? nullptr : frame->query;
        }
        if (owner) {
          const auto &table = owner->tables.at(binding.table).definition;
          const auto *type = table && binding.column < table->columns.size()
              ? table->columns[binding.column].sqlType.get() : nullptr;
          bindPostgresCompositeType(e, type);
        }
      } else if (postgresTypes && e.localSymbol) {
        if (e.extraOrEmpty().localRecordMember && e.extraOrEmpty().localRecord && e.kind != ExprKind::Star) {
          const auto field = std::find_if(e.extraOrEmpty().localRecord->columns.begin(), e.extraOrEmpty().localRecord->columns.end(),
                                          [&](const auto &column) { return column.name == e.name.back(); });
          if (field != e.extraOrEmpty().localRecord->columns.end()) bindPostgresCompositeType(e, field->sqlType.get());
        } else if (!e.extraOrEmpty().localRecordMember) {
          const auto local = std::find_if(names.localSymbols().begin(), names.localSymbols().end(),
                                          [&](const auto &symbol) { return symbol.symbol == e.localSymbol; });
          if (local != names.localSymbols().end() && local->sqlType) {
            if (local->recordDefinition && !local->sqlType->arrayDimensions)
              setPostgresComposite(e, local->recordDefinition, *local->sqlType);
            else bindPostgresCompositeType(e, local->sqlType.get());
          }
        }
      }
    }
    for (auto it = postgresCalls.rbegin(); it != postgresCalls.rend(); ++it) {
      if ((visits++ & 255u) == 0) checkStop(c);
      auto &call = m.expressions.at(*it);
      call.type = validateRoutine(call.name, call.argumentCount(), false, call.origin, &call,
                                  namedActuals(m, call.operands), false, &m);
    }
    for (auto it = compositeWork.rbegin(); it != compositeWork.rend(); ++it) {
      if ((visits++ & 255u) == 0) checkStop(c);
      bindPostgresCompositeExpression(m, m.expressions.at(*it));
    }
    for (auto it = oracleAccess.rbegin(); it != oracleAccess.rend(); ++it) {
      if ((visits++ & 255u) == 0) checkStop(c);
      bindOracleCollectionAccess(m, m.expressions.at(*it));
    }
  }

} // namespace quesail::sql::compiler::model_detail
