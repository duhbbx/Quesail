// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"

namespace quesail::sql::compiler::model_detail {

auto Lowering::shapeForTables(const ModelSelect &m,
                                              const Visible &visible) -> std::shared_ptr<const Shape> {
    auto shape = std::make_shared<Shape>();
    for (auto i : visible) {
      const auto &t = m.tables.at(i);
      if (!t.definition) {
        shape->complete = false;
        shape->arityKnown = false;
        continue;
      }
      chargeColumns(t.definition->columns.size());
      shape->complete &= t.definition->complete;
      shape->arityKnown &= t.definition->arityKnown;
      for (std::size_t j = 0; j < t.definition->columns.size(); ++j) {
        const auto &col = t.definition->columns[j];
        if (t.sqliteJsonWalk && col.name == "rowid") continue;
        shape->columns.push_back({col.name, col.type, {{i, j, m.id}}, col.hidden});
      }
    }
    return shape;
  }

void Lowering::bindPostgresReturning(const PostgresReturning<NamePart> &syntax,
                             ModelStatement &m, Visible &visible) {
    auto &output = m.postgresReturning.emplace();
    output.origin = syntax.origin;
    if (!c.options.postgresAtLeast(18)) return;
    std::set<std::string> names;
    for (const auto index : visible) names.insert(m.scope.tables.at(index).name);
    std::set<DmlRowVersion> versions;
    const auto append = [&](DmlRowVersion version, std::string label) {
      auto row = *m.target;
      row.name = {label};
      row.alias = std::move(label);
      row.pseudo = true;
      row.rowVersion = version;
      visible.push_back(m.tables.size());
      m.scope.tables.push_back({row.alias, m.tables.size()});
      m.tables.push_back(std::move(row));
    };
    for (const auto &alias : syntax.aliases) {
      checkStop(c);
      auto label = identifier(c, alias.name);
      output.aliases.push_back({alias.version, label, alias.origin});
      if (!versions.insert(alias.version).second) {
        c.report(DiagnosticCode::DuplicateAlias, alias.origin, "OLD or NEW may be specified only once in RETURNING WITH");
      } else if (!names.insert(label).second) {
        c.report(DiagnosticCode::DuplicateAlias, alias.name.range, "RETURNING row alias conflicts with another relation: " + label);
      } else append(alias.version, std::move(label));
    }
    // Explicit aliases take precedence. Existing relations can also hide the
    // implicit old/new names without making the RETURNING list ambiguous.
    for (const auto &[version, label] : {std::pair{DmlRowVersion::Old, "old"}, std::pair{DmlRowVersion::New, "new"}})
      if (!versions.count(version) && names.insert(label).second) append(version, label);
  }

auto Lowering::insertedRow(const ModelStatement &m, const ModelConflict &arm) -> ModelTable {
    ModelTable incoming;
    incoming.name = {arm.rowAlias};
    incoming.alias = arm.rowAlias;
    incoming.pseudo = true;
    const auto &target = m.target->definition;
    auto written = m.columns;
    if (m.insertSource == InsertSource::Assignments) {
      for (const auto &assignment : m.assignments)
        written.push_back(m.expressions.at(assignment.targets.front()).name.back());
    } else if (written.empty() && target && target->complete && !m.rows.empty() &&
               m.rows.front().size() == target->columns.size()) {
      for (const auto &column : target->columns)
        written.push_back(column.name);
    }
    const auto &names = arm.columnAliases.empty() ? written : arm.columnAliases;
    TableDefinition shape;
    shape.name = arm.rowAlias;
    shape.complete = shape.arityKnown = !names.empty();
    chargeColumns(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
      checkStop(c);
      ColumnDefinition field;
      if (target && i < written.size()) {
        const auto column = std::find_if(target->columns.begin(), target->columns.end(),
            [&](const auto &candidate) { return columnEquals(candidate.name, written[i]); });
        if (column != target->columns.end()) field = *column;
      }
      field.name = names[i];
      shape.columns.push_back(std::move(field));
    }
    incoming.definition = std::make_shared<const TableDefinition>(std::move(shape));
    return incoming;
  }

auto Lowering::relationShapes(const ModelSelect &m) -> std::vector<std::shared_ptr<const Shape>> {
    std::vector<std::shared_ptr<const Shape>> shapes;
    for (const auto &r : m.relations) {
      checkStop(c);
      if (!r.left) {
        shapes.push_back(shapeForTables(m, {r.table}));
        continue;
      }
      const auto &a = *shapes.at(r.left - 1);
      const auto &b = *shapes.at(r.right - 1);
      auto out = std::make_shared<Shape>();
      out->complete = a.complete && b.complete;
      out->arityKnown = a.arityKnown && b.arityKnown;
      // NATURAL keys are implicit reads. If one side is missing from the
      // catalog the server may join on additional, locally invisible names.
      if (outputUsage.enabled() && r.natural && !out->complete)
        for (const auto &input : m.tables) outputUsage.whole(input);
      if (dialectSemanticTraits(c.dialect).isSqlite) {
        sqliteJoinColumns(m, r, a, b, *out);
        chargeColumns(out->columns.size());
        shapes.push_back(std::move(out));
        continue;
      }
      auto usingNames = r.usingColumns;
      if (r.natural)
        for (const auto &col : a.columns)
          if (std::any_of(b.columns.begin(), b.columns.end(),
                          [&](const auto &other) {
                            return columnEquals(other.name, col.name);
                          }))
            usingNames.push_back(col.name);
      std::vector<std::string> merged;
      for (const auto &name : usingNames) {
        if (std::any_of(merged.begin(), merged.end(), [&](const auto &item) {
              return columnEquals(item, name);
            })) {
          c.report(DiagnosticCode::DuplicateAlias, m.origin,
                   "duplicate USING column: " + name);
          continue;
        }
        merged.push_back(name);
        std::vector<ShapeColumn> left, right;
        for (const auto &col : a.columns)
          if (columnEquals(col.name, name))
            left.push_back(col);
        for (const auto &col : b.columns)
          if (columnEquals(col.name, name))
            right.push_back(col);
        if (outputUsage.enabled()) {
          for (const auto &column : left) outputUsage.joinKey(m, column.bindings);
          for (const auto &column : right) outputUsage.joinKey(m, column.bindings);
        }
        if ((a.complete && left.size() != 1) ||
            (b.complete && right.size() != 1)) {
          c.report(DiagnosticCode::UnknownColumn, m.origin,
                   "USING column must occur once on each side: " + name);
          continue;
        }
        if (left.size() == 1 && right.size() == 1) {
          auto col = left.front();
          col.bindings.insert(col.bindings.end(),
                              right.front().bindings.begin(),
                              right.front().bindings.end());
          if (col.type != right.front().type)
            col.type = ValueType::Unknown;
          out->columns.push_back(std::move(col));
        }
      }
      for (const auto *side : {&a, &b})
        for (const auto &col : side->columns)
          if (!std::any_of(merged.begin(), merged.end(), [&](const auto &item) {
                return columnEquals(item, col.name);
              }))
            out->columns.push_back(col);
      chargeColumns(out->columns.size());
      shapes.push_back(std::move(out));
    }
    return shapes;
  }

void Lowering::sqliteJoinColumns(const ModelSelect &m, const ModelRelation &relation,
                         const Shape &left, const Shape &right, Shape &out) {
    const bool keepRight = relation.join == JoinKind::Right;
    const bool full = relation.join == JoinKind::Full;
    out.hasRightOuter = left.hasRightOuter || right.hasRightOuter || keepRight || full;
    out.columns = left.columns;
    if (!relation.natural && relation.usingColumns.empty()) {
      out.columns.insert(out.columns.end(), right.columns.begin(), right.columns.end());
      return;
    }

    using Positions = std::map<std::string, std::vector<std::size_t>>;
    const auto positions = [&](const Shape &input) {
      Positions result;
      for (std::size_t i = 0; i < input.columns.size(); ++i) {
        if ((i & 255u) == 0) checkStop(c);
        if (input.columns[i].hidden && relation.natural) continue;
        result[asciiUpper(input.columns[i].name)].push_back(i);
      }
      return result;
    };
    const auto leftPositions = positions(left), rightPositions = positions(right);
    std::set<std::string> keys;
    for (const auto &name : relation.usingColumns) keys.insert(asciiUpper(name));
    if (relation.natural)
      for (const auto &entry : rightPositions)
        if (leftPositions.count(entry.first)) keys.insert(entry.first);

    std::vector<bool> omitRight(right.columns.size());
    for (const auto &key : keys) {
      checkStop(c);
      const auto a = leftPositions.find(key), b = rightPositions.find(key);
      // Record both sides before SQLite chooses the visible coalesced
      // column, including the case where just one source is catalogued.
      if (outputUsage.enabled()) {
        if (a != leftPositions.end()) outputUsage.joinKey(m, left.columns[a->second.front()].bindings);
        if (b != rightPositions.end()) outputUsage.joinKey(m, right.columns[b->second.front()].bindings);
      }
      if ((left.complete && a == leftPositions.end()) || (right.complete && b == rightPositions.end())) {
        c.report(DiagnosticCode::UnknownColumn, m.origin, "USING column must occur on each side: " + key);
        continue;
      }
      if (a == leftPositions.end() || b == rightPositions.end()) {
        out.arityKnown = false;
        continue;
      }
      if ((left.hasRightOuter || keepRight || full) && (a->second.size() != 1 || b->second.size() != 1)) {
        c.report(DiagnosticCode::AmbiguousColumn, m.origin, "ambiguous SQLite USING column with right or full join: " + key);
        continue;
      }
      const auto rightIndex = b->second.front();
      omitRight[rightIndex] = true;
      auto &column = out.columns[a->second.front()];
      const auto &source = right.columns[rightIndex];
      if (keepRight) {
        column.bindings = source.bindings;
        column.type = source.type;
      } else if (full) {
        column.bindings.insert(column.bindings.end(), source.bindings.begin(), source.bindings.end());
        if (column.type != source.type) column.type = ValueType::Unknown;
      }
    }
    for (std::size_t i = 0; i < right.columns.size(); ++i)
      if (!omitRight[i]) out.columns.push_back(right.columns[i]);
  }

void Lowering::validateFirebirdUpsert(const ModelStatement &model, const Statement &statement,
                             const TableDefinition *definition) {
    const auto &keys = model.firebirdUpsert->matching;
    validateTargetColumns(keys, statement.firebirdUpsert->matching, definition, "MATCHING");
    const auto *matching = keys.empty()
        ? (definition && definition->primaryKeyKnown ? &definition->primaryKey : nullptr) : &keys;
    if (!matching) return;
    if (matching->empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, statement.target->range,
               "Firebird UPDATE OR INSERT requires MATCHING when the target has no primary key");
      return;
    }
    if (model.columns.empty()) return;
    for (std::size_t i = 0; i < matching->size(); ++i)
      if (std::none_of(model.columns.begin(), model.columns.end(),
                       [&](const auto &column) { return columnEquals(column, (*matching)[i]); })) {
        const auto origin = keys.empty() ? statement.target->range : statement.firebirdUpsert->matching[i].range;
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "Firebird matching column requires a supplied value: " + (*matching)[i]);
      }
  }

void Lowering::validateTargetColumns(const std::vector<std::string> &columns,
                             const std::vector<NamePart> &written,
                             const TableDefinition *def,
                             std::string_view operation) {
    if (columns.size() > c.options.limits.columnsPerQuery) {
      c.report(DiagnosticCode::ResourceLimit,
               written[c.options.limits.columnsPerQuery].range,
               std::string(operation)+" target column limit exceeded");
      return;
    }
    std::set<std::string> seen;
    std::set<std::size_t> matched;
    for (std::size_t i = 0; i < columns.size(); ++i) {
      checkStop(c);
      const auto &col = columns[i];
      bool duplicate = !seen.insert(mysqlColumnNames() ? asciiUpper(col) : col).second;
      bool missing = false;
      if (def && !duplicate) {
        const auto found = std::find_if(def->columns.begin(), def->columns.end(),
            [&](const auto &declared) { return declaredColumnEquals(declared, col); });
        if (found != def->columns.end())
          duplicate = !matched.insert(found - def->columns.begin()).second;
        else
          missing = def->complete;
      }
      if (duplicate) {
        c.report(DiagnosticCode::InvalidQueryShape, written[i].range,
                 "duplicate " + std::string(operation) + " column: " + col);
      } else if (missing) {
        c.report(DiagnosticCode::UnknownColumn, written[i].range,
                 "unknown " + std::string(operation) + " column: " + col);
      }
    }
  }

void Lowering::validateDamengIdentityWrites(const ModelSelect &m, const Statement &syntax) {
    if (!m.target || !m.target->definition || !m.target->definition->damengGeneratedColumn ||
        m.target->definition->damengGeneratedColumn->kind == IdentityKind::None)
      return;
    const auto &definition = *m.target->definition;
    const auto &generated = *definition.damengGeneratedColumn;
    const bool manualIdentity = generated.kind == IdentityKind::Identity;
    const auto validateUpdate = [&](const std::vector<Assignment> &assignments) {
      if (!manualIdentity) return;
      for (const auto &assignment : assignments)
        for (const auto id : assignment.targets) {
          const auto &target = m.expressions.at(id);
          if (!target.name.empty() && columnEquals(target.name.back(), generated.name))
            c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                     "Dameng identity columns cannot be updated");
        }
    };
    const auto &state = m.context.damengIdentityInsert;
    const bool matchingState = state && state->enabled && !state->table.empty() &&
        relationEquals(state->table.back(), definition.name) &&
        (state->table.size() < 2 || definition.schema.empty() ||
         relationEquals(state->table.front(), definition.schema));
    const auto writtenColumn = [&](const std::vector<std::string> &columns) {
      return std::find_if(columns.begin(), columns.end(), [&](const auto &column) {
        return columnEquals(column, generated.name);
      });
    };
    const auto validateExplicit = [&](SourceRange origin) {
      if (manualIdentity && state && !matchingState)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "explicit identity values require SET IDENTITY_INSERT ON for this table");
    };
    const auto validateValue = [&](ExprId id) {
      const auto &value = m.expressions.at(id);
      if (value.kind == ExprKind::Default || (manualIdentity && value.kind == ExprKind::Null &&
                                              matchingState && !state->replaceNull))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 value.kind == ExprKind::Default ? "Dameng auto-generated keys cannot use DEFAULT" :
                     "NULL identity values require WITH REPLACE NULL");
    };
    const auto implicitAutoOrdinal = [&]() {
      std::size_t index = 0;
      if (!definition.complete || !definition.arityKnown || manualIdentity)
        return std::optional<std::size_t>{};
      for (const auto &field : definition.columns) {
        if (field.hidden) continue;
        if (columnEquals(field.name, generated.name)) return std::optional<std::size_t>{index};
        ++index;
      }
      return std::optional<std::size_t>{};
    };
    if (m.kind == StatementKind::Update) validateUpdate(m.assignments);
    if (m.kind == StatementKind::Insert) {
      std::optional<std::size_t> index;
      if (m.columns.empty()) index = implicitAutoOrdinal();
      else if (const auto match = writtenColumn(m.columns); match != m.columns.end()) {
        index = static_cast<std::size_t>(match - m.columns.begin());
        validateExplicit(syntax.columns[*index].range);
      }
      if (index)
        for (const auto &row : m.rows)
          if (*index < row.size()) validateValue(row[*index]);
    }
    for (const auto &arm : m.mergeClauses) {
      validateUpdate(arm.assignments);
      const auto match = writtenColumn(arm.columns);
      if (match != arm.columns.end()) {
        const auto index = static_cast<std::size_t>(match - arm.columns.begin());
        validateExplicit(arm.origin);
        if (index < arm.values.size()) validateValue(arm.values[index]);
      } else if (arm.columns.empty()) {
        const auto index = implicitAutoOrdinal();
        if (index && *index < arm.values.size()) validateValue(arm.values[*index]);
      }
    }
  }

void Lowering::validateH2GeneratedValueRows(const ModelSelect &m, const TableDefinition &table) {
    if (std::all_of(table.columns.begin(), table.columns.end(), [](const auto &column) { return column.writable; }))
      return;
    std::vector<std::pair<std::size_t, std::string_view>> generated;
    if (m.columns.empty()) {
      if (!table.complete || !table.arityKnown) return;
      std::size_t index = 0;
      for (const auto &column : table.columns) {
        if (column.hidden) continue;
        if (!column.writable) generated.emplace_back(index, column.name);
        ++index;
      }
    } else for (std::size_t index = 0; index < m.columns.size(); ++index) {
      checkStop(c);
      const auto &name = m.columns[index];
      if (std::any_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
            return !column.writable && columnEquals(column.name, name);
          })) generated.emplace_back(index, name);
    }
    for (const auto &row : m.rows) {
      checkStop(c);
      for (const auto &[index, name] : generated) {
        if (index >= row.size()) continue;
        const auto &value = m.expressions.at(row[index]);
        if (value.kind != ExprKind::Default)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "H2 generated column only accepts DEFAULT in a VALUES row: " + std::string(name));
      }
    }
  }

void Lowering::validateHsqlDbInsertPeriodValues(const ModelStatement &statement, const TableDefinition &table) {
    if (statement.identityOverride == IdentityOverride::User ||
        (statement.columns.empty() && (!table.complete || !table.arityKnown))) return;
    const auto columnCount = statement.columns.empty() ? table.columns.size() : statement.columns.size();
    for (std::size_t i = 0; i < columnCount; ++i) {
      checkStop(c);
      const auto column = statement.columns.empty() ? table.columns.begin() + i
          : std::find_if(table.columns.begin(), table.columns.end(),
                         [&](const auto &entry) { return columnEquals(entry.name, statement.columns[i]); });
      if (column == table.columns.end() || !column->hsqlDbBoundary) continue;
      for (const auto &row : statement.rows) {
        if (i >= row.size()) continue;
        const auto &value = statement.expressions.at(row[i]);
        if (value.kind != ExprKind::Default)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "HyperSQL period column " + column->name + " requires DEFAULT or OVERRIDING USER VALUE");
      }
    }
  }

void Lowering::validateVerticaProjection(ModelStatement &statement, const ModelSelect &source) {
    const auto &ddl = *statement.ddl;
    const auto &projection = *ddl.verticaProjection;
    const auto &anchor = source.tables.front();
    if (anchor.definition && anchor.definition->kindKnown && anchor.definition->kind != ObjectKind::Table)
      c.report(DiagnosticCode::InvalidQueryShape, anchor.sourceNameOrigin,
               "Vertica projection requires a physical anchor table");
    const auto contextName = [&](const auto &name, std::size_t position) -> std::string_view {
      if (name.size() >= position) return name[name.size() - position];
      return position == 3 ? statement.context.database : statement.context.schema;
    };
    for (std::size_t position : {2, 3}) {
      const auto target = contextName(ddl.name, position);
      const auto origin = contextName(anchor.name, position);
      if (!target.empty() && !origin.empty() && !relationEquals(target, origin))
        c.report(DiagnosticCode::InvalidQueryShape, anchor.sourceNameOrigin,
                 "a Vertica projection and its anchor table must share database and schema");
    }
    const auto features = inspectQueryFeatures(source, c.dialect, c.options.limits.nodes, c.options.shouldStop);
    if (features && (features->window ||
        (features->aggregate && projection.kind != VerticaProjectionKind::LiveAggregate)))
      c.report(DiagnosticCode::InvalidQueryShape, source.origin,
               "Vertica projection window functions are unavailable and aggregates require GROUP BY");
    auto shape = output(source);
    if (!projection.columns.empty() && shape.arityKnown && projection.columns.size() != shape.columns.size())
      c.report(DiagnosticCode::InvalidQueryShape, projection.origin,
               "Vertica projection column list must match the SELECT output width");
    std::set<std::string> names;
    for (const auto &column : projection.columns) {
      checkStop(c);
      if (!names.insert(asciiUpper(column.name)).second)
        c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Vertica projection column: " + column.name);
    }
    for (std::size_t i = 0; i < std::min(shape.columns.size(), projection.columns.size()); ++i)
      shape.columns[i].name = projection.columns[i].name;
    for (auto &column : shape.columns) column.writable = false;
    shape.kind = ObjectKind::Projection;
    shape.verticaProjectionEnabled = true;
    shape.verticaProjectionHasRange = projection.lower &&
        (statement.expressions.at(projection.lower).kind != ExprKind::Null ||
         statement.expressions.at(projection.upper).kind != ExprKind::Null);
    if (shape.arityKnown && !projection.columns.empty() && projection.columns.size() == shape.columns.size())
      shape.complete = true;
    chargeColumns(shape.columns.size());
    statement.derivedTableDefinition = std::make_shared<const TableDefinition>(std::move(shape));
    const auto boundColumn = [&](ExprId id) -> std::optional<ColumnBinding> {
      const auto &expression = source.expressions.at(id);
      if (expression.outputColumn && *expression.outputColumn < source.projections.size())
        return source.expressions.at(source.projections[*expression.outputColumn].expression).binding;
      return expression.binding;
    };
    const auto verifyOrder = [&](ExprId id, std::size_t position) {
      if (position >= source.projections.size()) return;
      const auto actual = boundColumn(id);
      const auto expected = boundColumn(source.projections[position].expression);
      if (actual && expected &&
          std::tie(actual->scope, actual->table, actual->column) != std::tie(expected->scope, expected->table, expected->column))
        c.report(DiagnosticCode::InvalidQueryShape, source.expressions.at(id).origin,
                 "Vertica projection partition, grouping and Top-K ordering keys must follow SELECT list order");
    };
    if (source.limitBy) {
      std::size_t position = 0;
      for (const auto key : source.limitBy->keys) verifyOrder(key, position++);
      for (const auto &key : source.limitBy->order) verifyOrder(key.expression, position++);
    } else {
      for (std::size_t i = 0; i < source.groupBy.size(); ++i) verifyOrder(source.groupBy[i], i);
    }
  }

void Lowering::validateImplicitInsertWidth(const ModelSelect &m, std::size_t supplied,
                                   SourceRange origin) {
    if (!m.target || !m.target->definition || !m.target->definition->complete ||
        !m.target->definition->arityKnown)
      return;
    const auto &definition = *m.target->definition;
    const auto &generated = definition.damengGeneratedColumn;
    const bool dameng = c.options.extension == SqlExtension::Dameng;
    const bool skipIdentity = dameng && generated && generated->kind == IdentityKind::Identity;
    const auto width = static_cast<std::size_t>(std::count_if(definition.columns.begin(), definition.columns.end(),
        [&](const auto &field) {
          return !field.hidden && (field.writable || dialectSemanticTraits(c.dialect).isH2) &&
              (!skipIdentity || !columnEquals(generated->name, field.name));
        }));
    if (dialectSemanticTraits(c.dialect).isH2 && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "H2 VALUES without a target list requires one value per visible column");
    else if (dialectSemanticTraits(c.dialect).isHsqlDb && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "HyperSQL INSERT without a target list requires one value per visible column");
    else if (dialectSemanticTraits(c.dialect).isDerby && m.kind == StatementKind::Merge && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Derby MERGE INSERT requires one value per implied target column");
    else if (dialectSemanticTraits(c.dialect).isDb2 && m.kind == StatementKind::Merge && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Db2 MERGE INSERT without a column list must supply one value per visible target column");
    else if (dialectSemanticTraits(c.dialect).isKsqlDb && m.insertSource == InsertSource::Values && supplied != width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "ksqlDB INSERT VALUES without a column list must supply every key and value column");
    else if (hasFeatureGrammar(activeProfile(), SqlFeature::MySqlGeneratedColumns) && supplied != width &&
             std::any_of(definition.columns.begin(), definition.columns.end(), mysql_generated::computed))
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "省略列名时必须提供所有可见列的值，生成列可使用 DEFAULT 占位");
    else if (dameng && generated && generated->kind != IdentityKind::None && supplied < width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "Dameng INSERT without a column list must supply every writable column");
    else if (supplied > width)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "INSERT supplies more values than the target has columns");
  }

auto Lowering::matchesTable(const ModelSelect &m, std::size_t i, const std::vector<std::string> &prefix,
                    const BasicInformixRelationLocation<std::string> *location) const -> bool {
    const auto &t = m.tables[i];
    if (location) {
      if (t.query || t.pseudo || !t.alias.empty() || t.name.empty() || prefix.empty() ||
          !relationEquals(prefix.back(), t.name.back())) return false;
      const auto *source = t.informixLocation.get();
      if ((source && source->server) || location->server)
        if (!source || source->server != location->server || source->database != location->database)
          return false;
      const auto database = informixDatabase(m, t);
      if (location->database && !database.empty() && !relationEquals(*location->database, database))
        return false;
      if (prefix.size() == 1) return true;
      const std::string_view owner = t.name.size() > 1 ? t.name.front() :
          t.definition ? t.definition->schema : std::string_view{};
      return owner.empty() || relationEquals(prefix.front(), owner);
    }
    if (dialectSemanticTraits(c.dialect).isInformix && !prefix.empty() && t.alias.empty() && t.informixLocation &&
        !m.context.database.empty() && !relationEquals(informixDatabase(m, t), m.context.database))
      return false;
    if (m.context.olapCatalogs && (prefix.size() == 2 || prefix.size() == 3)) {
      const auto path = detail::olapTablePath(t, &m.context);
      return !path.database.empty() && relationEquals(prefix.back(), t.name.back()) &&
             relationEquals(prefix[prefix.size() - 2], path.database) &&
             (prefix.size() == 2 || (!path.catalog.empty() && relationEquals(prefix.front(), path.catalog)));
    }
    if (prefix.size() == 2 && t.name.size() == 1 && relationEquals(t.name.back(), prefix.back())) {
      const auto owner = detail::baseTableOwner(c.dialect, c.options.extension, t);
      if (!owner.empty() && relationEquals(owner, prefix.front())) return true;
    }
    if (dialectSemanticTraits(c.dialect).isTrino && prefix.size() > 1)
      return detail::matchesTrinoTablePath(t, m.context, prefix, prefix.size(),
          [&](const auto &a, const auto &b) { return relationEquals(a, b); });
    return (dialectSemanticTraits(activeProfile()).isNativeOracle &&
            oracleSchemaQualifiedRelation(t, prefix)) ||
           (t.pseudo && (dialectSemanticTraits(c.dialect).isSqlServer || m.trigger) && prefix.size() == 1 &&
            asciiUpper(prefix[0]) == asciiUpper(t.alias)) ||
           (prefix.size() == 1 && i < m.scope.tables.size() &&
            relationEquals(prefix[0], m.scope.tables[i].name)) ||
           (t.alias.empty() && prefix.size() == t.name.size() &&
            std::equal(prefix.begin(), prefix.end(), t.name.begin(),
                       [&](const auto &a, const auto &b) {
                         return relationEquals(a, b);
                       }));
  }

void Lowering::expandOracleGroupingWildcards(ModelSelect &m, const Visible &visible, const Shape &shape) {
    if (std::none_of(m.projections.begin(), m.projections.end(), [&](const auto &projection) {
          return m.expressions.at(projection.expression).kind == ExprKind::Star;
        }) || std::any_of(m.relations.begin(), m.relations.end(), [](const auto &relation) {
          return relation.natural || !relation.usingColumns.empty();
        })) return;

    struct Wildcard {
      std::size_t projection;
      std::vector<std::string> qualifier;
      std::vector<ColumnBinding> fields;
    };
    std::vector<Wildcard> expansions;
    std::set<std::size_t> checkedTables;
    std::size_t fieldCount = 0;
    const bool insensitiveColumns = catalog && catalog->columnNameEquals("a", "A");
    const bool insensitiveRelations = catalog && catalog->relationNameEquals("a", "A");
    const auto relationKey = [&](const std::string &name) { return insensitiveRelations ? asciiUpper(name) : name; };
    std::map<std::string, std::size_t> aliases;
    for (const auto table : visible) ++aliases[relationKey(m.scope.tables.at(table).name)];
    const auto knownTable = [&](std::size_t id) {
      if (!checkedTables.insert(id).second) return true;
      const auto &definition = m.tables.at(id).definition;
      if (!definition || !definition->complete || !definition->arityKnown) return false;
      std::set<std::string> names;
      for (const auto &column : definition->columns) {
        checkStop(c);
        if (column.name.empty() ||
            !names.insert(insensitiveColumns ? asciiUpper(column.name) : column.name).second)
          return false;
      }
      return true;
    };

    for (std::size_t i = 0; i < m.projections.size(); ++i) {
      checkStop(c);
      const auto &projection = m.projections[i];
      const auto &value = m.expressions.at(projection.expression);
      if (value.kind != ExprKind::Star) continue;
      if (!projection.alias.empty() || value.extraOrEmpty().localRecordMember) return;
      Wildcard expansion{i, value.name, {}};
      if (!expansion.qualifier.empty()) expansion.qualifier.pop_back();
      if (expansion.qualifier.empty()) {
        if (m.projections.size() != 1) {
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "unqualified * must be the only Oracle SELECT item");
          return;
        }
        if (!shape.complete || !shape.arityKnown) return;
        for (const auto &column : shape.columns) {
          checkStop(c);
          if (column.hidden) continue;
          if (column.bindings.size() != 1 || column.bindings.front().scope != m.id) return;
          const auto binding = column.bindings.front();
          const auto &alias = m.scope.tables.at(binding.table).name;
          const auto match = aliases.find(relationKey(alias));
          if ((visible.size() > 1 && alias.empty()) || match == aliases.end() || match->second != 1 ||
              !knownTable(binding.table)) return;
          expansion.fields.push_back(binding);
        }
      } else {
        std::optional<std::size_t> table;
        for (const auto candidate : visible) {
          if (!matchesTable(m, candidate, expansion.qualifier)) continue;
          if (table) return;
          table = candidate;
        }
        if (!table || !knownTable(*table)) return;
        const auto &columns = m.tables.at(*table).definition->columns;
        for (std::size_t column = 0; column < columns.size(); ++column)
          if (!columns[column].hidden) expansion.fields.push_back({*table, column, m.id});
      }
      if (expansion.fields.empty()) return;
      fieldCount += expansion.fields.size();
      if (fieldCount > c.options.limits.columnsPerQuery ||
          m.expressions.size() + fieldCount > c.options.limits.nodes)
        limit("Oracle grouping wildcard expansion exceeds the column or expression limit");
      expansions.push_back(std::move(expansion));
    }

    const auto width = m.projections.size() - expansions.size() + fieldCount;
    if (width > c.options.limits.columnsPerQuery) limit("expanded Oracle SELECT list exceeds the column limit");
    chargeColumns(fieldCount);
    std::vector<ModelProjection> projection;
    projection.reserve(width);
    auto next = expansions.begin();
    for (std::size_t i = 0; i < m.projections.size(); ++i) {
      if (next == expansions.end() || next->projection != i) {
        projection.push_back(std::move(m.projections[i]));
        continue;
      }
      const auto origin = m.expressions.at(m.projections[i].expression).origin;
      for (const auto binding : next->fields) {
        checkStop(c);
        const auto &column = m.tables.at(binding.table).definition->columns.at(binding.column);
        ModelExpression field;
        field.kind = ExprKind::Name;
        field.origin = origin;
        field.name = next->qualifier;
        if (field.name.empty() && !m.scope.tables.at(binding.table).name.empty())
          field.name.push_back(m.scope.tables.at(binding.table).name);
        field.name.push_back(column.name);
        field.nameQuoted.assign(field.name.size(), true);
        field.type = column.type;
        if (column.sqlType) field.sqlType = c.model.types.intern(*column.sqlType);
        field.binding = binding;
        const auto ref = static_cast<ExprId>(m.expressions.size());
        m.expressions.push_back(std::move(field));
        projection.push_back({ref, {}});
      }
      ++next;
    }
    m.projections = std::move(projection);
  }

void Lowering::validateJsonOutputNames(const ModelSelect &m) {
    const bool path = m.sqlServerOutput->mode == SqlServerOutputMode::JsonPath;
    constexpr unsigned scalar = 1, nested = 2;
    std::map<std::pair<std::size_t, std::string>, std::size_t> edges;
    std::vector<unsigned> properties(1);
    for (const auto &projection : m.projections) {
      checkStop(c);
      const auto &expression = m.expressions.at(projection.expression);
      if (expression.kind == ExprKind::Star) continue;
      const auto property = !projection.alias.empty() ? projection.alias :
          expression.kind == ExprKind::Name && !expression.name.empty() ? expression.name.back() : std::string{};
      if (property.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "FOR JSON requires an alias for each unnamed select expression");
        continue;
      }
      if (!path) continue;
      if (property.front() == '.' || property.back() == '.' || property.find("..") != std::string::npos) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "invalid dotted property name in FOR JSON PATH");
        continue;
      }
      std::size_t parent = 0, begin = 0;
      bool conflict = false;
      while (true) {
        checkStop(c);
        const auto dot = property.find('.', begin);
        const auto [edge, inserted] = edges.try_emplace(
            {parent, property.substr(begin, dot == std::string::npos ? dot : dot - begin)}, properties.size());
        if (inserted) {
          if (properties.size() >= c.options.limits.nodes)
            limit("FOR JSON property path limit exceeded");
          properties.push_back(0);
        }
        parent = edge->second;
        if (dot == std::string::npos) {
          conflict |= properties[parent] != 0;
          properties[parent] |= scalar;
          break;
        }
        conflict |= (properties[parent] & scalar) != 0;
        properties[parent] |= nested;
        begin = dot + 1;
      }
      if (conflict)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "conflicting property name in FOR JSON PATH");
    }
  }

static SourceRange findTokenRangeIn(const std::vector<Token> &tokens,
                                    const std::vector<std::string> &parts,
                                    SourceRange within, std::size_t searchFrom = 0) {
  if (parts.empty()) return within;
  const std::size_t start = std::max(within.begin, searchFrom);
  auto strip = [](std::string_view v) {
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                          (v.front() == '`' && v.back() == '`') ||
                          (v.front() == '[' && v.back() == ']')))
      return v.substr(1, v.size() - 2);
    return v;
  };
  auto matchesPart = [&](const Token &t, const std::string &part) {
    return (t.kind == TokenKind::Word || t.kind == TokenKind::Identifier) &&
           asciiUpper(strip(t.value)) == asciiUpper(strip(part));
  };
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].range.begin < start) continue;
    if (tokens[i].range.begin >= within.end) break;
    if (tokens[i].range.end > within.end || !matchesPart(tokens[i], parts.front())) continue;
    std::size_t last = i;
    bool ok = true;
    for (std::size_t p = 1; p < parts.size(); ++p) {
      std::size_t j = last + 1;
      while (j < tokens.size() && tokens[j].kind == TokenKind::Comment) ++j;
      if (j >= tokens.size() || tokens[j].range.end > within.end ||
          tokens[j].kind != TokenKind::Symbol || tokens[j].value != ".") { ok = false; break; }
      ++j;
      while (j < tokens.size() && tokens[j].kind == TokenKind::Comment) ++j;
      if (j >= tokens.size() || tokens[j].range.end > within.end ||
          !matchesPart(tokens[j], parts[p])) { ok = false; break; }
      last = j;
    }
    if (ok) return {tokens[i].range.begin, tokens[last].range.end};
  }
  return within;
}

void Lowering::validateDerbyUpdatableCursor(const ModelSelect &query) {
    const auto &cursor = *query.derbyCursor;
    const auto features = inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
    const bool subquery = std::any_of(query.expressions.begin(), query.expressions.end(),
                                     [](const auto &expression) { return expression.query != 0; });
    const auto *source = query.tables.size() == 1 ? &query.tables.front() : nullptr;
    const auto *table = source ? source->definition.get() : nullptr;
    if (!source || source->query || source->name.empty() || (table && table->kindKnown && table->kind != ObjectKind::Table) ||
        query.valuesQuery || query.distinct || !query.orderBy.empty() ||
        !query.groupBy.empty() || !query.groupingSets.empty() || query.having || subquery ||
        (features && (features->aggregate || features->window || features->tableFunction))) {
      c.report(DiagnosticCode::InvalidQueryShape, cursor.origin,
               "Derby FOR UPDATE requires a simple SELECT over one base table");
      return;
    }
    if (!table || !table->complete) return;
    for (std::size_t i = 0; i < cursor.columns.size(); ++i) {
      checkStop(c);
      if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return columnEquals(column.name, cursor.columns[i]);
          }))
        c.report(DiagnosticCode::UnknownColumn,
                 findTokenRangeIn(c.tokens, {cursor.columns[i]}, cursor.origin),
                 "Derby FOR UPDATE column not found: " + cursor.columns[i]);
    }
  }

void Lowering::validateRowLockTargets(ModelSelect &m, const Visible &visible,
                                      const std::shared_ptr<const Shape> &shape) {
    const bool postgres = dialectSemanticTraits(c.dialect).isPostgres;
    const auto nullable = postgres ? detail::nullableJoinInputs(m, [&] { checkStop(c); })
                                   : std::vector<bool>(m.tables.size());
    const auto knownNullableTable = [&](std::size_t i) {
      const auto &table = m.tables[i];
      return nullable[i] && !table.query && !table.postgresTableFunction && !table.postgresJsonTable &&
          table.definition && table.definition->kind == ObjectKind::Table;
    };
    std::set<std::size_t> lockedTables;
    for (const auto &lock : m.rowLocks) {
      if (postgres && lock.targets.empty()) {
        for (std::size_t i = 0; i < m.tables.size(); ++i)
          if (knownNullableTable(i)) {
            c.report(DiagnosticCode::InvalidQueryShape, lock.origin,
                     "row locking cannot be applied to the nullable side of an outer join");
            break;
          }
      }
      std::size_t searchFrom = 0;
      for (const auto &name : lock.targets) {
        checkStop(c);
        const SourceRange origin = findTokenRangeIn(c.tokens, name, lock.origin, searchFrom);
        if (origin.begin != lock.origin.begin || origin.end != lock.origin.end) searchFrom = origin.end;
        if (dialectSemanticTraits(c.dialect).isOracle || dialectSemanticTraits(c.dialect).isFirebird) {
          ModelExpression column;
          column.kind = ExprKind::Name;
          column.name = name;
          column.origin = origin;
          // A schema-qualified name can address a relation written without a
          // schema. Resolve that spelling when the FROM source identifies its schema.
          if (name.size() == 3) {
            const auto unqualifiedTable = std::find_if(m.tables.begin(), m.tables.end(), [&](const auto &table) {
              return table.alias.empty() && table.name.size() == 1 && relationEquals(table.name.front(), name[1]);
            });
            if (unqualifiedTable != m.tables.end()) {
              const auto &schema = unqualifiedTable->definition && !unqualifiedTable->definition->schema.empty()
                  ? unqualifiedTable->definition->schema : m.context.schema;
              if (schema.empty()) continue;
              if (relationEquals(schema, name.front()))
                column.name.erase(column.name.begin());
            }
          }
          bindName(m, column, visible, {}, shape);
          continue;
        }
        if (postgres && name.size() != 1) {
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "locking clauses require unqualified table names or aliases");
          continue;
        }
        if (dialectSemanticTraits(c.dialect).isTiDb) {
          const auto present = std::any_of(m.tables.begin(), m.tables.end(), [&](const auto &table) {
            if (table.name.empty() || table.query) return false;
            return name.size() == 1
                ? (relationEquals(name.back(), table.name.back()) ||
                   (!table.alias.empty() && relationEquals(name.back(), table.alias)))
                : relationEquals(name.back(), table.name.back()) &&
                  (table.name.size() == 2 ? relationEquals(name.front(), table.name.front())
                                         : relationEquals(name.front(), m.context.database));
          });
          if (!present && catalog && catalog->tableLookupComplete(names, name) &&
              !catalog->findTable(names, name))
            c.report(DiagnosticCode::UnknownTable, origin, "TiDB lock target is absent from the current catalog");
          continue;
        }
        std::optional<std::size_t> match;
        for (std::size_t i = 0; i < m.tables.size(); ++i) {
          const auto &table = m.tables[i];
          if (table.pseudo) continue;
          const bool qualifiedBase = !postgres && name.size() == 2 && table.alias.empty() &&
              table.name.size() == 1 && relationEquals(name.back(), table.name.back()) &&
              (m.context.database.empty() || relationEquals(name.front(), m.context.database));
          if (!matchesTable(m, i, name) && !qualifiedBase) continue;
          if (match) {
            c.report(DiagnosticCode::InvalidQueryShape, origin, "ambiguous table in locking clause");
            break;
          }
          match = i;
        }
        if (!match) {
          c.report(DiagnosticCode::InvalidQueryShape, origin,
                   "lock target must name a table or its alias in the current FROM/JOIN");
        } else if (!postgres && !lockedTables.insert(*match).second) {
          c.report(DiagnosticCode::InvalidQueryShape, origin, "table is locked more than once in the query block");
        } else if (postgres) {
          const auto &table = m.tables[*match];
          if ((table.query && !table.name.empty()) ||
              table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction || table.postgresJsonTable)
            c.report(DiagnosticCode::InvalidQueryShape, origin, "explicit lock target cannot be a CTE or table function");
          else if (knownNullableTable(*match))
            c.report(DiagnosticCode::InvalidQueryShape, origin,
                     "row locking cannot be applied to the nullable side of an outer join");
        }
      }
    }
  }

auto Lowering::dorisWildcardColumns(const ModelSelect &m, const ModelProjection &projection,
                                           std::shared_ptr<const Shape> joined, bool diagnose) -> DorisWildcardColumns {
    DorisWildcardColumns result;
    const Frame frame{&m, relationLeaves(m, m.from, [&] { checkStop(c); }), std::move(joined)};
    const auto resolve = [&](const std::vector<std::string> &name, SourceRange origin,
                             std::string_view feature) -> std::optional<WildcardSlot> {
      checkStop(c);
      ModelExpression reference;
      reference.name = name;
      const auto found = lookup(frame, reference);
      if (found.bindings.size() > 1) {
        if (diagnose)
          c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous " + std::string(feature) + ": " + name.back());
      } else if (!found.complete) {
        result.complete = false;
      } else if (found.bindings.empty()) {
        if (diagnose)
          c.report(DiagnosticCode::UnknownColumn, origin, std::string(feature) + " not found: " + name.back());
      } else {
        const auto &binding = found.bindings.front();
        return WildcardSlot{binding.table, binding.column};
      }
      return std::nullopt;
    };
    for (const auto &column : projection.excludedColumns)
      if (const auto slot = resolve(column.name, column.origin, "wildcard exclusion column"))
        result.excluded.insert(*slot);
    std::set<std::string> targets;
    for (const auto &replacement : projection.replacements) {
      if (!targets.insert(asciiUpper(replacement.target)).second) {
        if (diagnose)
          c.report(DiagnosticCode::InvalidQueryShape, replacement.targetOrigin,
                   "replacement target is used more than once: " + replacement.target);
        continue;
      }
      if (const auto slot = resolve({replacement.target}, replacement.targetOrigin, "wildcard replacement target")) {
        if (result.excluded.count(*slot)) {
          if (diagnose)
            c.report(DiagnosticCode::InvalidQueryShape, replacement.targetOrigin,
                     "cannot replace a column removed by EXCEPT: " + replacement.target);
        } else {
          result.replacements.emplace(*slot, &replacement);
        }
      }
    }
    return result;
  }

auto Lowering::lowerProjection(const Projection &p, const std::unordered_map<ExprId, ExprId> &ids) -> ModelProjection {
    ModelProjection projection{ids.at(p.expression), {}};
    if (p.alias) projection.aliasOrigin = p.alias->range;
    projection.exclusionKeyword = p.exclusionKeyword;
    projection.replacementKeyword = p.replacementKeyword;
    projection.renameKeyword = p.renameKeyword;
    for (const auto &alias : p.trinoWildcardAliases) {
      auto name = identifier(c, alias);
      projection.trinoWildcardAliases.push_back(alias.quoted ? std::move(name) : asciiUpper(name));
    }
    for (const auto &column : p.excludedColumns)
      projection.excludedColumns.push_back({qualified(c, column),
                                            {column.front().range.begin, column.back().range.end}});
    for (const auto &replacement : p.replacements) {
      auto target = c.options.extension == SqlExtension::DuckDb
          ? rawIdentifier(c, replacement.target) : identifier(c, replacement.target);
      projection.replacements.push_back({ids.at(replacement.expression), std::move(target),
                                         replacement.targetOrigin});
    }
    for (const auto &rename : p.renames)
      projection.renames.push_back({qualified(c, rename.source),
          rawIdentifier(c, rename.target), rename.origin});
    return projection;
  }

auto Lowering::appendDuckDbWildcard(const ModelSelect &query, const ModelProjection &projection,
                            const Shape &joined, const std::vector<std::string> &prefix,
                            TableDefinition &result, bool diagnose, bool returning,
                            std::vector<DuckDbFieldName> *fieldNames) -> bool {
    Visible scope;
    if (returning && query.targetTable) scope.push_back(*query.targetTable);
    else if (query.from) scope = relationLeaves(query, query.from, [&] { checkStop(c); });
    if (!prefix.empty())
      scope.erase(std::remove_if(scope.begin(), scope.end(), [&](auto id) {
        return !matchesTable(query, id, prefix);
      }), scope.end());
    const auto &star = query.expressions.at(projection.expression);
    if (scope.empty() || (!prefix.empty() && scope.size() > 1)) {
      result.complete = result.arityKnown = false;
      if (diagnose && prefix.empty())
        c.report(DiagnosticCode::InvalidQueryShape, star.origin, "DuckDB wildcard requires a FROM relation");
      else if (diagnose && scope.size() > 1)
        c.report(DiagnosticCode::AmbiguousColumn, star.origin, "ambiguous DuckDB wildcard relation");
      return false;
    }

    using Address = std::vector<std::string>;
    const auto canonicalAddress = [](Address address) {
      for (auto &part : address) part = asciiUpper(part);
      return address;
    };
    std::map<Address, bool> excluded;
    for (const auto &name : projection.excludedColumns)
      excluded.emplace(canonicalAddress(name.name), false);
    std::map<Address, const std::string *> renamed;
    for (const auto &rename : projection.renames)
      renamed.emplace(canonicalAddress(rename.source), &rename.target);
    std::map<std::string, std::pair<const WildcardReplacement<std::string> *, bool>> replaced;
    for (const auto &replacement : projection.replacements)
      replaced.emplace(asciiUpper(replacement.target), std::make_pair(&replacement, false));

    std::map<WildcardSlot, std::size_t> coalesced;
    if (prefix.empty() && !returning)
      for (std::size_t i = 0; i < joined.columns.size(); ++i) {
        const auto &bindings = joined.columns[i].bindings;
        if (bindings.size() > 1)
          for (const auto &binding : bindings) coalesced.emplace(WildcardSlot{binding.table, binding.column}, i);
      }
    std::set<std::size_t> emittedUsingKeys;
    bool complete = returning || !prefix.empty() || joined.complete;
    bool widthKnown = returning || !prefix.empty() || joined.arityKnown;

    std::optional<std::set<WildcardSlot>> grouped;
    if (diagnose && !fieldNames && scope.size() == 1 && !projection.replacements.empty() &&
        !query.groupByAll && query.groupingSets.empty()) {
      const auto features = inspectQueryFeatures(query, c.dialect,
          std::min<std::size_t>(c.options.limits.nodes, 250000) * 4, c.options.shouldStop);
      if (features && (features->aggregate || !query.groupBy.empty() || query.having)) {
        grouped.emplace();
        for (const auto id : query.groupBy) {
          const auto &key = query.expressions.at(id);
          if (!key.binding || key.binding->scope != query.id) {
            grouped.reset();
            break;
          }
          grouped->emplace(key.binding->table, key.binding->column);
        }
      }
    }
    std::optional<std::string> ungrouped;

    for (const auto id : scope) {
      checkStop(c);
      const auto &table = query.tables.at(id);
      if (!table.definition) {
        complete = widthKnown = false;
        continue;
      }
      const auto &definition = *table.definition;
      complete &= definition.complete;
      widthKnown &= definition.arityKnown;
      chargeColumns(definition.columns.size());
      auto path = table.alias.empty() ? table.name : Address{table.alias};
      if (table.alias.empty()) {
        if (path.size() == 1 && !definition.schema.empty()) path.insert(path.begin(), definition.schema);
        if (path.size() == 2 && !definition.database.empty()) path.insert(path.begin(), definition.database);
      }
      const auto qualifier = canonicalAddress(std::move(path));
      const auto find = [&](auto &map, const std::string &column) {
        if (map.empty()) return map.end();
        Address address{column};
        auto entry = map.find(address);
        for (auto part = qualifier.rbegin(); entry == map.end() && part != qualifier.rend(); ++part) {
          address.insert(address.begin(), *part);
          entry = map.find(address);
        }
        return entry;
      };
      for (std::size_t index = 0; index < definition.columns.size(); ++index) {
        checkStop(c);
        const auto &column = definition.columns[index];
        const auto name = asciiUpper(column.name);
        if (const auto omit = find(excluded, name); omit != excluded.end()) {
          omit->second = true;
          continue;
        }
        const WildcardSlot slot{id, index};
        const auto usingKey = coalesced.find(slot);
        if (usingKey != coalesced.end() && !emittedUsingKeys.insert(usingKey->second).second) continue;
        const auto replacement = replaced.find(name);
        if (replacement != replaced.end()) {
          auto &[item, used] = replacement->second;
          if (used) continue;
          used = true;
          result.columns.push_back({item->target, query.expressions.at(item->expression).type});
          if (fieldNames) fieldNames->push_back({column.name, true});
        } else {
          auto field = column;
          if (usingKey != coalesced.end())
            field = {joined.columns[usingKey->second].name, joined.columns[usingKey->second].type};
          else if (prefix.empty() && scope.size() > 1) {
            field.sqlType.reset(); // A nullable join side can change the field's catalog nullability.
            field.nonNullKnown = false;
          }
          if (fieldNames) fieldNames->push_back({field.name, false});
          if (const auto rename = find(renamed, name); rename != renamed.end()) field.name = *rename->second;
          if (grouped && !ungrouped && !grouped->count(slot)) ungrouped = column.name;
          result.columns.push_back(std::move(field));
        }
        if (result.columns.size() > c.options.limits.columnsPerQuery)
          limit("derived output column limit exceeded");
      }
    }
    result.complete &= complete;
    result.arityKnown &= widthKnown;
    if (diagnose && complete) {
      for (const auto &name : projection.excludedColumns)
        if (!excluded.at(canonicalAddress(name.name)))
          c.report(DiagnosticCode::UnknownColumn, name.origin,
                   "DuckDB wildcard exclusion column not found: " + name.name.back());
      for (const auto &[name, replacement] : replaced) {
        (void)name;
        if (!replacement.second)
          c.report(DiagnosticCode::UnknownColumn, replacement.first->targetOrigin,
                   "DuckDB wildcard replacement target not found: " + replacement.first->target);
      }
      if (ungrouped)
        c.report(DiagnosticCode::InvalidQueryShape, star.origin,
                 "column must appear in GROUP BY or be aggregated: " + *ungrouped);
    }
    return complete;
  }

auto Lowering::sameDuckDbSelector(const ModelSelect &query, ExprId left, ExprId right) -> bool {
    const auto &a = *query.expressions.at(left).duckDbOrEmpty().columns;
    const auto &b = *query.expressions.at(right).duckDbOrEmpty().columns;
    if (a.kind != b.kind || a.literals.size() != b.literals.size()) return false;
    if (a.kind == DuckDbColumnSelectionKind::Lambda) return false;
    if (a.kind == DuckDbColumnSelectionKind::Computed) {
      const auto first = duckDbComputedPattern(query, query.expressions.at(left).operands.front());
      const auto second = duckDbComputedPattern(query, query.expressions.at(right).operands.front());
      return !first || !second || *first == *second;
    }
    if (!a.wildcard)
      return std::equal(a.literals.begin(), a.literals.end(), b.literals.begin(),
                        [](const auto &x, const auto &y) { return x.value == y.value; });
    if (a.qualifierSpelling != b.qualifierSpelling)
      return false;
    const auto excluded = [](const ModelProjection &wildcard) {
      std::set<std::vector<std::string>> names;
      for (const auto &item : wildcard.excludedColumns) names.insert(item.name);
      return names;
    };
    if (excluded(*a.wildcard) != excluded(*b.wildcard) ||
        a.wildcard->renames.size() != b.wildcard->renames.size() ||
        a.wildcard->replacements.size() != b.wildcard->replacements.size())
      return false;
    const auto renamed = [](const ModelProjection &wildcard) {
      std::map<std::vector<std::string>, std::string> aliases;
      for (const auto &item : wildcard.renames) aliases.emplace(item.source, item.target);
      return aliases;
    };
    if (renamed(*a.wildcard) != renamed(*b.wildcard)) return false;
    const auto targets = [](const ModelProjection &wildcard) {
      std::set<std::string> fields;
      for (const auto &item : wildcard.replacements) fields.insert(item.target);
      return fields;
    };
    return targets(*a.wildcard) == targets(*b.wildcard);
  }

auto Lowering::duckDbLiteralRegex(std::string_view pattern) -> std::optional<DuckDbLiteralRegex> {
    if (pattern.size() > 256 || std::any_of(pattern.begin(), pattern.end(), [](unsigned char ch) { return ch >= 128; }))
      return {};
    DuckDbLiteralRegex result;
    if (pattern.substr(0, 4) == "(?i)") {
      result.insensitive = true;
      pattern.remove_prefix(4);
    }
    if (!pattern.empty() && pattern.front() == '^') {
      result.prefix = true;
      pattern.remove_prefix(1);
    }
    if (!pattern.empty() && pattern.back() == '$') {
      result.suffix = true;
      pattern.remove_suffix(1);
    }
    if ((!result.prefix || !result.suffix) && (pattern == ".*" || pattern == "(.*)")) {
      result.prefix = result.suffix = false;
      result.alternatives.emplace_back();
      return result;
    }
    const bool grouped = pattern.size() >= 2 && pattern.front() == '(' && pattern.back() == ')';
    if (grouped) {
      pattern.remove_prefix(1);
      pattern.remove_suffix(1);
    }
    constexpr std::string_view operators = "\\.^$*+?{}[]()";
    while (true) {
      const auto split = pattern.find('|');
      const auto literal = pattern.substr(0, split);
      if (literal.find_first_of(operators) != std::string_view::npos ||
          (!grouped && split != std::string_view::npos && (result.prefix || result.suffix)))
        return {};
      result.alternatives.emplace_back(result.insensitive ? asciiUpper(literal) : std::string(literal));
      if (split == std::string_view::npos) break;
      pattern.remove_prefix(split + 1);
    }
    return result;
  }

auto Lowering::duckDbComputedPattern(const ModelSelect &query, ExprId id, std::size_t depth) -> std::optional<std::string> {
    if (depth == 24) return {};
    const auto &e = query.expressions.at(id);
    const auto fold = [&](ExprId child) { return duckDbComputedPattern(query, child, depth + 1); };
    if (e.kind == ExprKind::String && e.value.size() <= 256) return e.value;
    if (e.kind == ExprKind::Binary && e.value == "CONCAT" && e.operands.size() == 2) {
      auto left = fold(e.operands.front());
      const auto right = fold(e.operands.back());
      if (left && right && left->size() + right->size() <= 256) {
        *left += *right;
        return left;
      }
    } else if (e.kind == ExprKind::Call && e.name.size() == 1 && !e.nameQuoted.front() && e.operands.size() == 1 &&
               (asciiUpper(e.name.front()) == "UPPER" || asciiUpper(e.name.front()) == "LOWER")) {
      auto value = fold(e.operands.front());
      if (value && std::none_of(value->begin(), value->end(), [](unsigned char ch) { return ch >= 128; })) {
        if (asciiUpper(e.name.front()) == "UPPER") return asciiUpper(*value);
        for (auto &ch : *value)
          if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
        return value;
      }
    }
    return {};
  }

auto Lowering::expandDuckDbColumns(const ModelSelect &query, ExprId id, bool returning,
                                      std::vector<DuckDbFieldName> &names) -> TableDefinition {
    const auto &expression = query.expressions.at(id);
    const auto &selector = *expression.duckDbOrEmpty().columns;
    using Kind = DuckDbColumnSelectionKind;
    TableDefinition result;
    std::optional<std::string> computed;
    const DuckDbColumnLiteral *literal = selector.kind == Kind::Regex ? &selector.literals.front() : nullptr;
    SourceRange patternRange = literal ? literal->origin : expression.origin;
    if (selector.kind == Kind::Lambda && !query.from && !(returning && query.targetTable)) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS requires a FROM relation");
      result.arityKnown = result.complete = false;
      return result;
    }
    if (selector.kind == Kind::Computed) {
      const auto id = expression.operands.front();
      const auto &argument = query.expressions.at(id);
      patternRange = argument.origin;
      std::vector<ExprId> work{id};
      while (!work.empty()) {
        const auto child = work.back();
        work.pop_back();
        checkStop(c);
        const auto &part = query.expressions.at(child);
        if (part.kind == ExprKind::Name || part.query) {
          c.report(DiagnosticCode::InvalidQueryShape, part.origin,
                   "DuckDB COLUMNS selector cannot capture query columns or subqueries");
          break;
        }
        work.insert(work.end(), part.operands.begin(), part.operands.end());
      }
      if (argument.kind == ExprKind::Null || argument.kind == ExprKind::Number ||
          argument.kind == ExprKind::BinaryLiteral || argument.kind == ExprKind::Boolean)
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 "DuckDB COLUMNS selector expects a text pattern or a list of column names");
      computed = duckDbComputedPattern(query, id);
    }
    const bool dynamic = literal || selector.kind == Kind::Computed;
    const auto pattern = literal ? duckDbLiteralRegex(literal->value) :
        computed ? duckDbLiteralRegex(*computed) : std::optional<DuckDbLiteralRegex>{};
    if (dynamic && !pattern) {
      if (!query.from && !(returning && query.targetTable))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS requires a FROM relation");
      result.arityKnown = result.complete = false;
      return result;
    }
    if (selector.kind == Kind::Names && selector.literals.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS needs a nonempty list of names");
      result.arityKnown = result.complete = false;
      return result;
    }
    auto prefix = selector.wildcard ? query.expressions.at(selector.wildcard->expression).name :
                                     std::vector<std::string>{};
    if (!prefix.empty()) prefix.pop_back();
    const auto &joined = *queryShapes.at(query.id);
    const ModelProjection allColumns{id, {}};
    const auto &wildcard = selector.wildcard ? *selector.wildcard : allColumns;
    appendDuckDbWildcard(query, wildcard, joined, prefix, result, true, returning, &names);
    if (selector.kind == Kind::Lambda) {
      const auto resolve = [&](const ColumnDefinition &column, std::size_t index) {
        return duckDbColumnLambdaMatches(query, expression.operands.front(), column.name, index + 1,
                                         duckDbColumnEvaluationBudget);
      };
      std::vector<ColumnDefinition> selected;
      std::vector<DuckDbFieldName> selectedNames;
      if (result.complete && result.arityKnown) {
        for (std::size_t i = 0; i < result.columns.size(); ++i) {
          checkStop(c);
          const auto matches = resolve(result.columns[i], i);
          if (!matches) {
            result.arityKnown = result.complete = false;
            break;
          }
          if (!*matches) continue;
          selected.push_back(std::move(result.columns[i]));
          selectedNames.push_back(std::move(names[i]));
        }
        if (result.complete && selected.empty())
          c.report(DiagnosticCode::UnknownColumn, expression.origin, "no DuckDB source columns match the COLUMNS lambda");
      } else {
        result.arityKnown = result.complete = false;
      }
      if (!result.complete) {
        selected.clear();
        selectedNames.clear();
      }
      result.columns = std::move(selected);
      names = std::move(selectedNames);
      return result;
    }
    if (selector.kind == Kind::Names || pattern) {
      if (pattern && pattern->insensitive && std::any_of(result.columns.begin(), result.columns.end(), [](const auto &col) {
            return std::any_of(col.name.begin(), col.name.end(), [](unsigned char ch) { return ch >= 128; });
          })) {
        names.clear();
        result.columns.clear();
        result.arityKnown = result.complete = false;
        return result;
      }
      std::map<std::string, bool> requested;
      if (!pattern)
        for (const auto &literal : selector.literals) requested.emplace(asciiUpper(literal.value), false);
      std::vector<ColumnDefinition> selected;
      std::vector<DuckDbFieldName> selectedNames;
      for (std::size_t i = 0; i < result.columns.size(); ++i) {
        checkStop(c);
        const auto found = requested.find(asciiUpper(result.columns[i].name));
        if (pattern ? !pattern->matches(result.columns[i].name) : found == requested.end()) continue;
        if (!pattern) found->second = true;
        selected.push_back(std::move(result.columns[i]));
        selectedNames.push_back(std::move(names[i]));
      }
      if (pattern && result.complete && selected.empty())
        c.report(DiagnosticCode::UnknownColumn, patternRange,
                 "no DuckDB source columns match the COLUMNS pattern");
      if (!pattern && result.complete)
        for (const auto &literal : selector.literals)
          if (!requested.at(asciiUpper(literal.value)))
            c.report(DiagnosticCode::UnknownColumn, literal.origin,
                     "DuckDB COLUMNS selected a name absent from FROM: " + literal.value);
      result.columns = std::move(selected);
      names = std::move(selectedNames);
    }
    return result;
  }

void Lowering::prepareDuckDbColumns(ModelSelect &query) {
    if (std::none_of(query.expressions.begin(), query.expressions.end(), [](const auto &e) { return bool(e.duckDbOrEmpty().columns); }))
      return;
    constexpr auto incompatible = std::numeric_limits<ExprId>::max();
    std::vector<ExprId> selectors(query.expressions.size());
    std::vector<bool> allowed(query.expressions.size());
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      if ((id & 127u) == 0) checkStop(c);
      const auto &e = query.expressions[id];
      auto &selected = selectors[id];
      if (e.duckDbOrEmpty().columns) {
        selected = id;
        continue;
      }
      for (const auto child : e.operands) {
        const auto candidate = selectors[child];
        if (candidate && e.kind == ExprKind::Call && e.name.size() == 1 &&
            !e.nameQuoted.front() && asciiUpper(e.name.front()) == "UNPACK") {
          c.report(DiagnosticCode::UnsupportedSyntax, e.origin,
                   "DuckDB UNPACK requires variadic column-expansion semantics");
          selected = incompatible;
          break;
        }
        if (!candidate || selected == incompatible) continue;
        if (!selected || candidate == selected || candidate == incompatible) selected = candidate;
        else if (!sameDuckDbSelector(query, selected, candidate)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "all DuckDB COLUMNS selectors in one expression must match");
          selected = incompatible;
        }
      }
    }
    const auto prepare = [&](ModelProjection &projection, bool returning) {
      const auto root = projection.expression;
      const auto id = selectors[root];
      if (!id) return;
      allowed[root] = true;
      if (id == incompatible) return;
      std::vector<DuckDbFieldName> sourceNames;
      auto result = expandDuckDbColumns(query, id, returning, sourceNames);
      const auto &rootExpression = query.expressions[root];
      // Only an explicit alias overrides each expanded field's native label.
      const auto alias = projection.implicitAlias ? std::string_view{} : std::string_view(projection.alias);
      const auto form = query.expressions[id].duckDbOrEmpty().columns->kind;
      const bool pattern = form == DuckDbColumnSelectionKind::Regex || form == DuckDbColumnSelectionKind::Computed;
      if (!pattern && alias.find('\\') != std::string_view::npos) {
        for (std::size_t i = 0; i < alias.size(); ++i) {
          if (alias[i] != '\\') continue;
          if (++i == alias.size() || (alias[i] != '\\' && alias[i] != '0')) {
            c.report(DiagnosticCode::InvalidQueryShape, rootExpression.origin,
                     "DuckDB COLUMNS aliases without a regular expression only allow \\\\ and \\0 escapes");
            result.complete = false;
            break;
          }
        }
      }
      for (std::size_t i = 0; i < result.columns.size(); ++i) {
        checkStop(c);
        auto &column = result.columns[i];
        const auto &source = sourceNames[i];
        if (pattern && alias.find('\\') != std::string_view::npos) {
          column.name.clear();
          result.complete = false;
        } else if (!alias.empty()) {
          column.name.clear();
          const auto append = [&](std::string_view text) {
            if (text.size() > c.options.limits.sourceBytes - duckDbGeneratedNameBytes)
              limit("DuckDB COLUMNS generated alias budget exceeded");
            duckDbGeneratedNameBytes += text.size();
            column.name += text;
          };
          for (std::size_t p = 0; p < alias.size(); ++p) {
            if (alias[p] == '\\' && p + 1 < alias.size()) {
              const auto escape = alias[++p];
              if (escape == '0') append(source.replaced ? std::string_view{"\\0"} : source.source);
              else append(alias.substr(p, 1));
            } else {
              append(alias.substr(p, 1));
            }
          }
        } else if (root != id) {
          if (source.replaced) {
            column.name.clear();
            result.complete = false;
          } else {
            column.name = source.source;
          }
        }
        if (root != id) {
          column.type = rootExpression.kind == ExprKind::Cast || rootExpression.kind == ExprKind::IsNull
              ? rootExpression.type : ValueType::Unknown;
          column.sqlType.reset();
          column.nonNullKnown = false;
        }
      }
      projection.duckDbExpanded = std::make_shared<const TableDefinition>(std::move(result));
    };
    for (auto &projection : query.projections) prepare(projection, false);
    for (auto &projection : query.returning) prepare(projection, true);
    const auto clause = [&](ExprId root) {
      const auto id = selectors[root];
      if (!id) return;
      allowed[root] = true;
      if (id == incompatible) return;
      std::vector<DuckDbFieldName> names;
      const auto result = expandDuckDbColumns(query, id, false, names);
      if (result.complete && result.columns.empty() &&
          query.expressions[id].duckDbOrEmpty().columns->kind != DuckDbColumnSelectionKind::Lambda)
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions[id].origin,
                 "DuckDB COLUMNS expanded to no columns in this clause");
    };
    if (query.kind == StatementKind::Select) {
      clause(query.where);
      for (const auto id : query.distinctOn) clause(id);
      for (const auto &item : query.orderBy) clause(item.expression);
    }
    for (std::size_t i = query.expressions.size(); i > 1; --i) {
      const auto id = i - 1;
      if (!selectors[id]) continue;
      checkStop(c);
      const auto &expression = query.expressions[id];
      if (allowed[id] && !expression.duckDbOrEmpty().columns)
        for (const auto child : expression.operands) allowed[child] = true;
      else if (!allowed[id] && expression.duckDbOrEmpty().columns)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "DuckDB COLUMNS is unavailable in this clause");
    }
  }

} // namespace quesail::sql::compiler::model_detail
