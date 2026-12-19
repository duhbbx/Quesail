#include "completion_internal.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "mysql_variables.hpp"

namespace quesail::sql::compiler::completion_detail {

auto Completer::resolvePrecedingColumnType(std::size_t endIdx) -> std::optional<ExpectedComparisonType> {
    auto prevNonComment = [&](std::size_t end) -> std::optional<std::size_t> {
      while (end > 0) {
        --end;
        if (before[end].kind != TokenKind::Comment) return end;
      }
      return std::nullopt;
    };
    const auto lhsTokOpt = prevNonComment(endIdx);
    if (!lhsTokOpt) return std::nullopt;
    const auto &lhsTok = before[*lhsTokOpt];
    if (lhsTok.kind == TokenKind::String)
      return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
    if (isSymbol(lhsTok, ")")) {
      const auto openOpt = openingParenthesis(*lhsTokOpt);
      if (openOpt && *openOpt > 0) {
        if (const auto fnOpt = prevNonComment(*openOpt); fnOpt && before[*fnOpt].kind == TokenKind::Word) {
          const auto fn = fold(before[*fnOpt].value);
          static const std::set<std::string_view> stringFuncs{
              "LOWER", "LCASE", "UPPER", "UCASE", "TRIM", "LTRIM", "RTRIM", "BTRIM",
              "SUBSTR", "SUBSTRING", "LEFT", "RIGHT", "CONCAT", "CONCAT_WS",
              "REPLACE", "REGEXP_REPLACE", "REVERSE", "LPAD", "RPAD", "SPLIT_PART",
              "INITCAP", "TRANSLATE", "TO_CHAR", "CHR", "CHAR",
              "GROUP_CONCAT", "STRING_AGG", "LISTAGG"};
          if (stringFuncs.count(fn))
            return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
          if (fn == "CAST" || fn == "TRY_CAST") {
            std::size_t depth = 0;
            for (std::size_t k = *openOpt + 1; k + 1 < *lhsTokOpt; ++k) {
              if (before[k].kind == TokenKind::Comment) continue;
              if (isSymbol(before[k], "(")) {
                ++depth;
                continue;
              }
              if (isSymbol(before[k], ")")) {
                if (depth) --depth;
                continue;
              }
              if (depth == 0 && wordAt(before, k, "AS")) {
                if (const auto nextNonComment = [&]() -> std::optional<std::size_t> {
                      for (std::size_t j = k + 1; j < *lhsTokOpt; ++j)
                        if (before[j].kind != TokenKind::Comment) return j;
                      return std::nullopt;
                    }()) {
                  if (before[*nextNonComment].kind == TokenKind::Word) {
                    const auto typeWord = fold(before[*nextNonComment].value);
                    if (typeWord == "CHAR" || typeWord == "VARCHAR" || typeWord == "VARCHAR2" ||
                        typeWord == "NVARCHAR" || typeWord == "NVARCHAR2" || typeWord == "NCHAR" ||
                        typeWord == "TEXT" || typeWord == "CLOB" || typeWord == "STRING" ||
                        typeWord == "CHARACTER")
                      return ExpectedComparisonType{ValueType::String, TypeFamily::VarCharacter};
                  }
                }
                break;
              }
            }
          }
          if (fn == "COALESCE" || fn == "IFNULL" || fn == "NVL" || fn == "NULLIF") {
            std::size_t depth = 0;
            std::optional<std::size_t> firstArgEnd;
            for (std::size_t k = *openOpt + 1; k < *lhsTokOpt; ++k) {
              if (before[k].kind == TokenKind::Comment) continue;
              if (isSymbol(before[k], "(")) ++depth;
              else if (isSymbol(before[k], ")")) {
                if (depth) --depth;
              } else if (depth == 0 && isSymbol(before[k], ",")) {
                firstArgEnd = k;
                break;
              }
            }
            if (firstArgEnd && *firstArgEnd > *openOpt + 1)
              return resolvePrecedingColumnType(*firstArgEnd);
          }
        }
      }
      return std::nullopt;
    }
    if (!ident(lhsTok)) return std::nullopt;
    std::vector<std::string> parts;
    parts.push_back(canonical(lhsTok));
    std::size_t pos = *lhsTokOpt;
    while (const auto dotOpt = prevNonComment(pos)) {
      if (!isSymbol(before[*dotOpt], ".")) break;
      const auto qOpt = prevNonComment(*dotOpt);
      if (!qOpt || !ident(before[*qOpt])) break;
      parts.push_back(canonical(before[*qOpt]));
      pos = *qOpt;
    }
    std::reverse(parts.begin(), parts.end());
    if (parts.empty()) return std::nullopt;
    const std::string &colName = parts.back();
    std::optional<ExpectedComparisonType> foundType;
    const bool qualified = parts.size() >= 2;
    for (const auto &relation : visible) {
      if (qualified) {
        if (!matchesTablePath(relation.table, relation.alias, parts, parts.size() - 1) &&
            !(parts.size() == 2 && relationKey(relation.alias) == relationKey(parts.front())))
          continue;
      }
      auto table = definition(relation);
      if (!table) continue;
      for (const auto &col : table->columns) {
        if (columnKey(col.name) == columnKey(colName)) {
          const TypeFamily fam = col.sqlType ? col.sqlType->family : TypeFamily::Unknown;
          bool colJson = false;
          if (col.sqlType && !col.sqlType->opaqueName.empty()) {
            const auto oq = fold(col.sqlType->opaqueName.back());
            colJson = (oq == "JSON" || oq == "JSONB");
          }
          if (col.type == ValueType::Unknown && fam == TypeFamily::Unknown && !colJson) continue;
          if (!foundType) foundType = ExpectedComparisonType{col.type, fam, colJson};
          else if (foundType->category != col.type || foundType->family != fam || foundType->isJson != colJson)
            return std::nullopt;
          break;
        }
      }
      if (qualified && foundType) return foundType;
    }
    return foundType;
  }

void Completer::clickHouseInterpolationColumns() {
    if (!cursorQuery || !qualifier.empty() || parameterPrefix) return;
    const auto &query = *cursorQuery;
    std::set<std::string> used;
    const auto skipColumn = [&](const ModelExpression &expression) {
      if (expression.kind == ExprKind::Name && !expression.name.empty())
        used.insert(expression.name.back());
    };
    for (const auto &order : query.orderBy) {
      stop();
      if (!order.clickHouseFill) continue;
      const auto &key = query.expressions.at(order.expression);
      skipColumn(key);
      if (key.outputColumn && *key.outputColumn < query.projections.size()) {
        const auto &projection = query.projections[*key.outputColumn];
        used.insert(projection.alias);
        skipColumn(query.expressions.at(projection.expression));
      }
    }
    if (query.clickHouseInterpolation)
      for (const auto &item : query.clickHouseInterpolation->items) {
        stop();
        skipColumn(query.expressions.at(item.target));
      }
    std::map<std::string, unsigned> occurrences;
    std::size_t examined = 0;
    for (const auto &relation : visible) {
      if (const auto table = definition(relation)) {
        for (const auto &column : table->columns) {
          stop();
          if (examined == options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          ++examined;
          ++occurrences[column.name];
        }
      }
    }
    for (const auto &projection : query.projections) {
      stop();
      if (!projection.alias.empty() && !used.count(projection.alias))
        add(projection.alias, spelling(projection.alias, quotedPrefix), "SELECT output to interpolate",
            CompletionKind::Column, 140);
    }
    for (const auto &[column, count] : occurrences)
      if (count == 1 && !used.count(column))
        add(column, spelling(column, quotedPrefix), "column to interpolate", CompletionKind::Column, 130);
  }

auto Completer::groupingAlias(ExprId root, bool groupKey,
                              const std::set<std::string> &partialSources) -> bool {
    std::vector<ExprId> pending{root};
    for (std::size_t visits = 0; !pending.empty(); ++visits) {
      if (visits == 128) return false;
      stop();
      const auto id = pending.back();
      pending.pop_back();
      const auto &expr = cursorQuery->expressions.at(id);
      if (expr.query || expr.extraOrEmpty().window || expr.localSymbol || expr.outputColumn) return false;
      switch (expr.kind) {
      case ExprKind::Name:
        if (expr.binding) {
          if (expr.binding->scope != cursorQuery->id) return false;
        } else if (!expr.extraOrEmpty().coalescedBindings.empty()) {
          if (std::any_of(expr.extraOrEmpty().coalescedBindings.begin(), expr.extraOrEmpty().coalescedBindings.end(),
                          [&](const auto &column) { return column.scope != cursorQuery->id; })) return false;
        } else {
          // Only explicit outputs of this block are candidates while the
          // input catalog is pending. Never admit an unknown qualifier.
          if (partialSources.empty() || expr.extraOrEmpty().rowBinding || expr.name.empty() || expr.name.size() > 2 ||
              (expr.name.size() == 2 && !partialSources.count(relationKey(expr.name.front())))) return false;
        }
        break;
      case ExprKind::Call: {
        const auto kind = callKind(expr, dialect);
        if (kind != RoutineKind::Scalar && (groupKey || kind != RoutineKind::Aggregate)) return false;
        break;
      }
      case ExprKind::Star:
        if (groupKey || id == root) return false;
        break;
      case ExprKind::Number: case ExprKind::String: case ExprKind::Null: case ExprKind::TypedLiteral:
      case ExprKind::Binary: case ExprKind::Unary: case ExprKind::Cast: case ExprKind::TypeAnnotation: case ExprKind::Case:
      case ExprKind::IsNull: case ExprKind::Between: case ExprKind::In:
        break;
      case ExprKind::Boolean: case ExprKind::TruthTest: case ExprKind::LikeEscape:
        if (!mysql(dialect)) return false;
        break;
      default: return false;
      }
      pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
    }
    return true;
  }

void Completer::exasolLocalAliases() {
    if (!cursorQuery || cursorQuery->kind != StatementKind::Select) return;
    if (cursorQuery->projections.size() > options.maxCatalogEntries) {
      result.truncated = true;
      return;
    }
    std::map<std::string_view, const ModelExpression *> members;
    for (const auto &projection : cursorQuery->projections) {
      stop();
      const auto &expression = cursorQuery->expressions.at(projection.expression);
      const auto name = exasolProjectionName(projection, expression);
      if (name.empty()) continue;
      const auto [it, inserted] = members.emplace(name, &expression);
      if (!inserted) it->second = nullptr;
    }
    for (const auto &[name, value] : members) {
      stop();
      if (!value) continue;
      const std::string alias(name);
      add(alias, spelling(alias, quotedPrefix), "SELECT alias in the current Exasol query", CompletionKind::Alias, 155);
    }
  }

void Completer::outputAliases() {
    for (const auto &name : clickHouseAliases)
      add(name, spelling(name, quotedPrefix), "ClickHouse scalar WITH alias", CompletionKind::Column, 146);
    if (aliasClause == AliasClause::None) return;
    if (cursorQuery->mySqlQueryGroup) {
      const auto &output = cursorQuery->tables.front().definition;
      if (!output) return;
      ColumnBudget budget(*this);
      std::map<std::string, std::size_t> counts;
      for (const auto &column : output->columns) {
        if (!budget.visit()) return; // Unseen labels could be duplicates.
        ++counts[fold(column.name)];
      }
      for (const auto &column : output->columns) {
        stop();
        if (!column.name.empty() && counts.at(fold(column.name)) == 1 && budget.accept(column.name))
          add(column.name, spelling(column.name, quotedPrefix), "parenthesized query output", CompletionKind::Column, 145);
      }
      return;
    }
    const bool grouping = aliasClause == AliasClause::GroupBy;
    const bool having = aliasClause == AliasClause::Having;
    const bool oracleGrouping = dialectMatches(dialect, DialectCompletionTag::Oracle) && (grouping || having);
    const bool nativePg = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.extension == SqlExtension::None;
    const bool expressionGrouping = oracleGrouping || (mysql(dialect) && (grouping || having)) ||
                                    (nativePg && grouping);
    const bool oraclePositions = oracleGrouping && grouping && !quotedPrefix &&
        cursorQuery->context.oracleGroupByPositionEnabled &&
        featureStatus(dialect, options.language, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available &&
        std::none_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &p) {
          return cursorQuery->expressions.at(p.expression).kind == ExprKind::Star;
        });
    const auto nameKey = [&](const std::string &name) { return joinColumnKey(name); };
    const auto implicit = nativePg
        ? postgresExpressionLabels(*cursorQuery, options.language.postgresAtLeast(14), [&] { stop(); })
        : std::vector<std::string>{};
    const auto labelAt = [&](std::size_t index) -> const std::string & {
      const auto &alias = cursorQuery->projections[index].alias;
      return nativePg && alias.empty() ? implicit[index] : alias;
    };
    std::map<std::string, std::size_t> counts, firstTarget;
    for (std::size_t i = 0; i < cursorQuery->projections.size(); ++i) {
      stop();
      const auto &projection = cursorQuery->projections[i];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns)
          ++counts[nameKey(field.name)];
      } else if (!labelAt(i).empty()) {
        const auto label = nameKey(labelAt(i));
        if (nativePg) {
          const auto [first, inserted] = firstTarget.try_emplace(label, i);
          if (!inserted && counts[label] == 1 && postgresSameTarget(*cursorQuery, first->second, i))
            continue;
        }
        ++counts[label];
      }
    }
    std::set<std::string> inputNames, partialSources;
    if (grouping || having) {
      // HAVING prefers actual grouped inputs. An ungrouped column can
      // share its spelling with a projected aggregate.
      const bool groupedInputsOnly = having && mysql(dialect);
      if (groupedInputsOnly)
        for (auto id : cursorQuery->groupBy) {
          stop();
          const auto &group = cursorQuery->expressions.at(id);
          if ((group.binding || !group.extraOrEmpty().coalescedBindings.empty()) && !group.name.empty())
            inputNames.insert(nameKey(group.name.back()));
        }
      // Input lookup is for precedence only. A wide join must not consume
      // the candidate budget before we reach the first SELECT output.
      ColumnBudget inputs(*this);
      for (const auto &table : cursorQuery->tables) {
        stop();
        if (!table.definition || !table.definition->complete) {
          if (!dialectMatches(dialect, DialectCompletionTag::MySql) || options.language.extension != SqlExtension::None) return;
          const auto alias = table.alias.empty() && !table.name.empty() ? table.name.back() : table.alias;
          partialSources.insert(relationKey(alias));
        }
        if (groupedInputsOnly || !table.definition) continue;
        for (const auto &column : table.definition->columns) {
          if (!inputs.visit()) return;
          auto key = nameKey(column.name);
          if (counts.count(key)) inputNames.insert(std::move(key));
        }
      }
    }
    ColumnBudget labels(*this);
    for (std::size_t index = 0; index < cursorQuery->projections.size(); ++index) {
      stop();
      const auto &projection = cursorQuery->projections[index];
      if (projection.compositeFields) {
        for (const auto &field : projection.compositeFields->columns) {
          stop();
          if (!labels.visit()) return;
          const auto key = nameKey(field.name);
          if (counts[key] == 1 && !inputNames.count(key) && labels.accept(field.name))
            add(field.name, spelling(field.name, quotedPrefix), "expanded output field", CompletionKind::Alias, 146);
        }
        continue;
      }
      const auto &label = labelAt(index);
      if (label.empty() && !oraclePositions) continue;
      if (nativePg && projection.alias.empty() && label == "?column?" && !quotedPrefix) continue;
      if (!labels.visit()) break;
      if (!oraclePositions && !labels.accept(label)) continue;
      if (expressionGrouping && !groupingAlias(projection.expression, grouping, partialSources)) continue;
      if (oraclePositions) {
        const auto ordinal = std::to_string(index + 1);
        add(ordinal, ordinal, projection.alias.empty() ? "SELECT output position" :
            "SELECT output position · " + projection.alias, CompletionKind::Keyword, 139);
      }
      if (label.empty()) continue;
      const auto name = nameKey(label);
      if (counts.at(name) > 1 || inputNames.count(name) ||
          (nativePg && firstTarget.at(name) != index)) continue;
      const auto &expr = cursorQuery->expressions.at(projection.expression);
      // Grouping keys must resolve to an eligible scalar projection.
      if (grouping && !expressionGrouping &&
          (expr.kind != ExprKind::Name || !expr.binding || expr.binding->scope != cursorQuery->id))
        continue;
      // ORDER BY sees implicit PostgreSQL output labels before the input
      // columns. Prefer the actual projected source when an identically
      // named column also exists in a join. Never qualify a written alias,
      // a merged USING key, an expression result or a set-operation label.
      if (nativePg && options.qualifyColumnsWithAlias && aliasClause == AliasClause::OrderBy &&
          !cursorQuery->setOperation && projection.alias.empty() && expr.kind == ExprKind::Name &&
          expr.binding && expr.binding->scope == cursorQuery->id && expr.extraOrEmpty().coalescedBindings.empty() &&
          expr.binding->table < cursorQuery->tables.size()) {
        const auto &sourceTable = cursorQuery->tables[expr.binding->table];
        if (!sourceTable.alias.empty() && !sourceTable.pseudo && !sourceTable.inferredFunctionAlias &&
            sourceTable.definition && expr.binding->column < sourceTable.definition->columns.size()) {
          const auto &column = sourceTable.definition->columns[expr.binding->column];
          if (label == column.name && !column.hidden) {
            add(sourceTable.alias + "." + label, spelling(sourceTable.alias) + "." + spelling(label, quotedPrefix),
                "SELECT output · " + std::string(valueTypeName(expr.type)), CompletionKind::Column, 145,
                std::string::npos, 0, result.replacement, label, column.comment);
            continue;
          }
        }
      }
      const bool pending = !partialSources.empty();
      add(label, spelling(label, quotedPrefix),
          std::string(pending ? "SELECT output · input names incomplete · " : "SELECT output · ") +
              valueTypeName(expr.type), CompletionKind::Column, pending ? 115 : 145);
    }
  }

auto Completer::matchesTablePath(const ModelTable &table, const std::string &alias,
                        const std::vector<std::string> &parts, std::size_t count) const -> bool {
    const auto equal = [&](const std::string &a, const std::string &b) {
      return relationKey(a) == relationKey(b) || (catalog && catalog->relationNameEquals(a, b));
    };
    if (dialectMatches(dialect, DialectCompletionTag::Trino) && count > 1)
      return detail::matchesTrinoTablePath(table, names, parts, count, equal);
    if (names.olapCatalogs && (count == 2 || count == 3)) {
      const auto path = detail::olapTablePath(table, &names);
      return !path.database.empty() && equal(parts[count - 1], alias) &&
             equal(parts[count - 2], std::string(path.database)) &&
             (count == 2 || (!path.catalog.empty() && equal(parts.front(), std::string(path.catalog))));
    }
    if (count == 2 && table.name.size() == 1 && equal(parts[1], alias)) {
      const auto owner = detail::baseTableOwner(dialect, options.language.extension, table);
      if (!owner.empty() && equal(parts.front(), std::string(owner))) return true;
    }
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && options.language.extension == SqlExtension::None && count == 2 &&
        oracleSchemaQualifiedRelation(table, {parts[0], parts[1]})) return true;
    return table.alias.empty() && count == table.name.size() &&
           std::equal(parts.begin(), parts.begin() + count, table.name.begin(), equal);
  }

void Completer::columns() {
    if (trinoRowCompletion) {
      if (parameterPrefix) return;
      if (!quotedPrefix && cursorQuery && (options.language.extension == SqlExtension::None ||
          options.language.extension == SqlExtension::PrestoSql) &&
          std::any_of(cursorQuery->projections.begin(), cursorQuery->projections.end(), [&](const auto &item) {
            const auto &projection = cursorQuery->expressions.at(item.expression);
            return projection.origin.begin <= cursor && cursor <= projection.origin.end;
          }))
        add("*", "*", "Expand all ROW fields", CompletionKind::Keyword, 158);
      const auto &row = *trinoRowCompletion;
      std::map<std::string, std::size_t> counts;
      for (const auto &name : row.names)
        if (!name.empty()) ++counts[asciiUpper(name)];
      for (std::size_t i = 0; i < row.names.size(); ++i) {
        const auto &name = row.names[i];
        if (!name.empty() && counts.at(asciiUpper(name)) == 1)
          add(name, spelling(name, quotedPrefix),
              std::string(dialectMatches(dialect, DialectCompletionTag::Trino) ? "Trino ROW field · " : "Struct field · ") +
                  (i < row.fields.size() ? std::string(valueTypeName(valueCategory(row.fields.at(i)))) : std::string("field")),
              CompletionKind::Column, 160);
      }
      return;
    }
    if (mySqlTransitionQualifier()) return;
    struct Column {
      std::string name;
      const VisibleRelation *source;
      ValueType type;
      bool qualifiedOnly;
      std::size_t depth;
      std::string comment;
      bool ambiguous = false;
      bool cached = false;
      bool primary = false;
      bool indexed = false;
      TypeFamily family = TypeFamily::Unknown;
    };
    std::vector<Column> columns;
    // Visible relations are visited from the current SELECT outwards.
    // Only siblings compete for a bare name. More distant rows can still
    // be addressed through their alias, never through a made-up qualifier.
    struct Nearest {
      std::size_t depth, count;
    };
    std::map<std::string, Nearest> nearest;
    std::set<std::pair<std::size_t, std::string>> incompleteSiblings;
    // An unknown inner row can bind a bare reference before a known
    // outer row. Only the nearest incomplete scope matters. A partial
    // table does not conflict with its own positively known fields.
    const VisibleRelation *nearestPartial = nullptr;
    bool multiplePartial = false;
    const bool selectExpression = qualifier.empty() &&
        ((expressionSlot && cursorQuery && cursorQuery->kind == StatementKind::Select &&
          !cursorQuery->mySqlQueryGroup) ||
         (partialSelectExpression && expect == Expect::Expression));
    const auto observe = [&](const std::string &name, std::size_t depth) {
      auto &group = nearest.try_emplace(columnKey(name), Nearest{depth, 0}).first->second;
      if (group.depth == depth) ++group.count;
    };
    std::set<std::string> locals;
    if (routineQueryContext && routineQueryContext->localPolicy != LocalNamePolicy::PreferColumns &&
        qualifier.empty())
      for (const auto &local : routineQueryContext->localSymbols())
        if (local.name.size() == 1) locals.insert(key(local.name.front()));
    using Site = SqlServerFullTextCompletion;
    const auto site = nameSite.sqlServerFullText;
    const bool mySqlFullText = nameSite.mySqlFullText == MySqlFullTextCompletion::Column;
    const bool fullTextColumn = mySqlFullText || site != Site::None;
    const bool property = site == Site::PropertyColumn;
    const auto matches = [&](const VisibleRelation &relation, const std::vector<std::string> &parts,
                             std::size_t count) {
      // INSERTED and DELETED have grammar-defined names even in CS databases.
      if (count == 1 && dialectMatches(dialect, DialectCompletionTag::SqlServer) && relation.table.pseudo)
        return fold(parts.front()) == fold(relation.alias);
      if (count == 1)
        return (!dialectMatches(dialect, DialectCompletionTag::PostgreSql) || relation.owner.empty()) &&
               (relationKey(parts.front()) == relationKey(relation.alias) ||
                (catalog && catalog->relationNameEquals(parts.front(), relation.alias)));
      return matchesTablePath(relation.table, relation.alias, parts, count);
    };
    const auto &first = mySqlFullText ? nameSite.mySqlFullTextFirstColumn : nameSite.sqlServerFullTextFirstColumn;
    const VisibleRelation *preferred = nullptr;
    if ((site == Site::Column || mySqlFullText) && !first.empty()) {
      // Both CONTAINS and MATCH require the same table throughout a list.
      // The first column may be unqualified and beyond the candidate limit.
      const auto lookupLimit = std::max(options.maxCatalogEntries, options.language.limits.inferredColumns);
      std::size_t inspected = 0;
      for (const auto &relation : visible) {
        stop();
        if (first.size() > 1) {
          if (!matches(relation, first, first.size() - 1)) continue;
        } else {
          const auto table = definition(relation);
          if (!table || !table->complete) {
            preferred = nullptr;
            break;
          }
          bool found = false;
          for (const auto &column : table->columns) {
            if ((inspected & 127u) == 0) stop();
            if (++inspected > lookupLimit) {
              result.truncated = true;
              return;
            }
            if (columnKey(column.name) == columnKey(first.front())) {
              found = true;
              break;
            }
          }
          if (!found) continue;
        }
        if (preferred) {
          preferred = nullptr;
          break;
        }
        preferred = &relation;
      }
      // An unresolved qualifier or ambiguous first column must not widen
      // a full-text list to unrelated joined tables.
      if (!preferred && (first.size() > 1 || visible.size() > 1)) return;
    }
    ColumnBudget budget(*this);
    // A prefix can match the alias in "u.id". Count the other relations'
    // columns too, otherwise a shared id appears unique and loses its prefix.
    const bool includeAliases = qualifier.empty() && !budget.wanted.empty() &&
        std::any_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return fold(relation.alias).rfind(budget.wanted, 0) == 0 ||
                 (!relation.owner.empty() && fold(relation.owner).rfind(budget.wanted, 0) == 0);
        });
    for (const auto &relation : visible) {
      stop();
      if (!qualifier.empty() && !matches(relation, qualifier, qualifier.size())) continue;
      auto table = definition(relation);
      if (!table || !table->complete) {
        if (!relation.owner.empty())
          incompleteSiblings.emplace(relation.depth, relationKey(relation.alias));
        if (selectExpression && !fullTextColumn && !relation.table.pseudo && !relation.table.rowVersion) {
          if (!nearestPartial || relation.depth < nearestPartial->depth) {
            nearestPartial = &relation;
            multiplePartial = false;
          } else if (relation.depth == nearestPartial->depth) {
            multiplePartial = true;
          }
        }
      }
      if (relation.table.oracleFlashback && relation.table.oracleFlashback->versions) {
        for (const auto name : oracleVersionColumnNames()) {
          if (table && std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
                return column.name == name;
              })) continue;
          if (columns.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          std::string spelling(name);
          observe(spelling, relation.depth);
          const auto type = oracleVersionColumnType(name);
          columns.push_back({std::move(spelling), &relation, type ? valueCategory(*type) : ValueType::Unknown, false, relation.depth, {}});
        }
      }
      if (!table) {
        // Use unverified names only for expression suggestions, never for
        // target lists, star expansion, full text indexes or writable fields.
        const auto &source = relation.table;
        const bool oracleAlias = dialectMatches(dialect, DialectCompletionTag::Oracle) && options.language.extension == SqlExtension::None &&
            qualifier.size() == 1 && !source.alias.empty() && !source.oracleDatabaseLink &&
            source.oracleSynonym == OracleSynonymResolution::None && !source.oracleRowSource &&
            !source.oracleFlashback && !source.pivot && !source.unpivot && !source.rowMatch;
        if (!catalog || (!mysql(dialect) && !oracleAlias) || fullTextColumn || expect != Expect::Expression ||
            nameSite.mySqlMember != MySqlMemberCompletion::None || source.query || source.workingTableOf ||
            source.name.empty() || source.pseudo || source.mysqlDual || source.rowVersion ||
            source.jsonTable || source.tiDbSnapshot || source.doltRevision || !source.columnAliases.empty() ||
            relation.incomingRow) continue;
        const auto shadows = [&](const std::string &cte) {
          return relationKey(cte) == relationKey(source.name.front());
        };
        if (source.name.size() == 1 && (std::any_of(ctes.begin(), ctes.end(), shadows) ||
            std::any_of(nameSite.ctes.begin(), nameSite.ctes.end(), shadows))) continue;
        catalog->visitCachedColumnNames(names, source.name, [&](std::string name) {
          if (!budget.visit()) return false;
          if (budget.accept(name, includeAliases)) {
            observe(name, relation.depth);
            columns.push_back({std::move(name), &relation, ValueType::Unknown, false, relation.depth, {}, false, true});
          }
          return true;
        });
        continue;
      }
      const bool qualifiedOnly = relation.table.rowVersion ||
          (relation.table.pseudo && relation.alias == "excluded" &&
           (dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::PostgreSql)));
      // PostgreSQL permits duplicate output labels. Qualifying such a
      // label by this same relation still leaves an ambiguous reference.
      const bool checkLabels = dialectMatches(dialect, DialectCompletionTag::PostgreSql) &&
          (relation.table.query || !relation.table.columnAliases.empty());
      std::map<std::string_view, std::size_t> positions;
      const auto primary = !relation.table.query && !relation.table.pseudo &&
              relation.table.columnAliases.empty() && !relation.incomingRow
          ? completionPrimaryKey(*table) : std::set<std::string>{};
      std::set<std::string> indexedLeading;
      if (!relation.table.query && !relation.table.pseudo &&
          relation.table.columnAliases.empty() && !relation.incomingRow) {
        for (const auto &idx : table->indexPrefixes)
          if (!idx.empty()) indexedLeading.insert(columnKey(idx.front()));
      }
      for (const auto &col : table->columns) {
        if (!budget.visit()) break;
        if (!budget.accept(col.name, includeAliases)) {
          if (checkLabels) {
            const auto duplicate = positions.find(col.name);
            if (duplicate != positions.end()) columns[duplicate->second].ambiguous = true;
          }
          continue;
        }
        if (!qualifiedOnly) observe(col.name, relation.depth);
        if (expect == Expect::JoinedUpdateColumn && col.mysqlGenerated != MySqlGeneratedStorage::Ordinary &&
            prefix.empty()) continue;
        if (nameSite.mySqlMember == MySqlMemberCompletion::Document &&
            (col.type == ValueType::Integer || col.type == ValueType::Decimal || col.type == ValueType::Boolean))
          continue;
        if (fullTextColumn && ((preferred && preferred != &relation) ||
              !(mySqlFullText ? possibleMySqlFullTextColumn(col.type, col.sqlType.get())
                              : possibleSqlServerFullTextColumn(col.type, col.sqlType.get()))))
          continue;
        if (checkLabels) {
          const auto [first, fresh] = positions.emplace(col.name, columns.size());
          if (!fresh) {
            columns[first->second].ambiguous = true;
            continue;
          }
        }
        const bool keyField = !primary.empty() && primary.count(columnKey(col.name));
        const bool idxField = !indexedLeading.empty() && indexedLeading.count(columnKey(col.name));
        const TypeFamily colFamily = col.sqlType ? col.sqlType->family : TypeFamily::Unknown;
        columns.push_back({col.name, &relation, col.type, qualifiedOnly, relation.depth, col.comment,
                           false, false, keyField, idxField, colFamily});
      }
    }
    const bool sqliteSharedSource = dialectMatches(dialect, DialectCompletionTag::Sqlite) && qualifier.size() == 1 &&
        !visible.empty() && visible.front().depth == 0 && !visible.front().owner.empty() &&
        std::all_of(visible.begin(), visible.end(), [&](const auto &relation) {
          return relation.depth || key(relation.alias) == key(qualifier.front());
        });
    if (!fullTextColumn && (qualifier.empty() || sqliteSharedSource) && !result.truncated &&
        nameSite.mySqlMember == MySqlMemberCompletion::None)
      mergedJoinColumns(locals);
    const auto expectedType = expect == Expect::Expression ? expectedComparisonType() : std::nullopt;
    const auto isNumeric = [](ValueType cat, TypeFamily fam) {
      return cat == ValueType::Integer || cat == ValueType::Decimal ||
             fam == TypeFamily::Integer || fam == TypeFamily::Numeric ||
             fam == TypeFamily::Decimal || fam == TypeFamily::Floating;
    };
    const auto isTemporal = [](TypeFamily fam) {
      return fam == TypeFamily::Date || fam == TypeFamily::Time || fam == TypeFamily::Timestamp;
    };
    const auto typesMatch = [&](const ExpectedComparisonType &expected, const Column &cand) {
      if (expected.family != TypeFamily::Unknown && cand.family != TypeFamily::Unknown) {
        if (expected.family == cand.family) return true;
        return isNumeric(expected.category, expected.family) && isNumeric(cand.type, cand.family);
      }
      if (isTemporal(expected.family) || isTemporal(cand.family)) return false;
      if (expected.category == ValueType::Unknown || cand.type == ValueType::Unknown) return false;
      if (expected.category == cand.type) return true;
      return isNumeric(expected.category, expected.family) && isNumeric(cand.type, cand.family);
    };
    for (const auto &col : columns) {
      if (col.ambiguous || col.name.empty()) continue;
      const auto slot = columnKey(col.name);
      const auto group = nearest.find(slot);
      const bool outer = group != nearest.end() && group->second.depth != col.depth;
      const bool shadowed = outer || (group != nearest.end() && group->second.count > 1);
      const auto &relation = *col.source;
      if (expect == Expect::JoinedUpdateColumn &&
          (relation.depth || relation.table.query || relation.table.pseudo ||
           assignedJoinColumns.count({relation.table.sourceNameOrigin.begin, slot}))) continue;
      // A missing sibling snapshot cannot prove that a short name is unique.
      const bool incomplete = !relation.owner.empty() && incompleteSiblings.count({relation.depth, relationKey(relation.alias)});
      if (outer && !qualifier.empty()) continue;
      if (qualifier.size() == 1 && !relation.owner.empty() && (shadowed || budget.truncated || incomplete)) continue;
      const bool mayBeShadowed = nearestPartial && nearestPartial->depth <= col.depth &&
          (nearestPartial != col.source || multiplePartial);
      const bool required = col.qualifiedOnly || sqlServerOutput || shadowed || incomplete || mayBeShadowed ||
          (((fullTextColumn && result.truncated) || budget.truncated) && visible.size() > 1) || locals.count(slot);
      // The display alias can fall back to a table name. Only the bound
      // table knows whether the query actually declared an alias.
      const bool preferAlias = options.qualifyColumnsWithAlias && selectExpression && !fullTextColumn &&
          !relation.table.alias.empty() && !relation.table.inferredFunctionAlias && !relation.table.pseudo;
      const bool qualified = qualifier.empty() && (required || preferAlias);
      if (qualified && (property || relation.alias.empty())) continue;
      const auto name = spelling(col.name, quotedPrefix);
      const auto sourceName = (relation.catalogOwner.empty() ? "" : relation.catalogOwner + ".") +
          (relation.owner.empty() ? relation.alias : relation.owner + "." + relation.alias);
      const auto label = qualified ? sourceName + "." + col.name : col.name;
      const auto insert = qualified ? relationPrefix(relation) + spelling(relation.alias) + "." + name : name;
      // At equal prefix quality prefer the current query block to an
      // outer row. A primary key breaks ties inside that block. Do not
      // move fuzzy hits above stronger matches or promote stale names.
      int priority = col.cached ? 110 : 130;
      const bool cleanMatch = !col.cached && expect == Expect::Expression &&
          (prefix.empty() || nameMatch(col.name, budget.wanted, false, false));
      if (cleanMatch) {
        if (mysql(dialect)) {
          if (!col.depth || !qualifier.empty()) priority += 2;
          if (col.primary) ++priority;
        }
        if (expectedType) {
          if (typesMatch(*expectedType, col))
            priority += prefix.empty() ? 18 : 8;
          else if (expectedType->family != TypeFamily::Unknown && col.family != TypeFamily::Unknown)
            priority += scoreExpectedTypeCompatibility(
                expectedType->category, expectedType->family,
                col.type, col.family, prefix.empty());
        }
        if (col.primary)
          priority += prefix.empty() ? 8 : 4;
        else if (col.indexed)
          priority += prefix.empty() ? 6 : 3;
      }
      // For required qualifiers keep alias-prefix matching as a fallback,
      // but prefer the actual field name when it includes literal dots.
      const bool rawName = !qualified || !required ||
          (col.name.find('.') != std::string::npos && nameMatch(col.name, budget.wanted, true, false));
      add(label, insert, (sourceName.empty() ? "derived column" : sourceName) + " · " +
              (col.cached ? "cached" : valueTypeName(col.type)) +
              (col.primary ? " · primary key" : (col.indexed ? " · IDX" : "")),
          CompletionKind::Column, priority, std::string::npos, 0, {std::size_t(-1), std::size_t(-1)},
          rawName ? std::string_view(col.name) : std::string_view{}, col.comment);
    }

    const bool hasAnyVisibleCatalogCols = std::any_of(
        visible.begin(), visible.end(), [](const VisibleRelation &rel) {
          return rel.table.definition && !rel.table.definition->columns.empty();
        });
    if (qualifier.empty() && !fullTextColumn && !result.truncated &&
        columns.empty() && !hasAnyVisibleCatalogCols) {
      bool inOrderByTopLevel = partialOrderOrGroupClause;
      std::optional<std::size_t> nearestSelectIdx;
      std::vector<std::size_t> beforeDepth(before.size(), 0);
      {
        std::size_t d = 0;
        for (std::size_t bi = 0; bi < before.size(); ++bi) {
          beforeDepth[bi] = d;
          if (isSymbol(before[bi], "(")) ++d;
          else if (isSymbol(before[bi], ")") && d > 0) --d;
        }
        const std::size_t caretDepth = d;
        bool insideWindowOver = false;
        for (std::size_t oi = before.size(); oi > 0;) {
          --oi;
          if (beforeDepth[oi] < caretDepth && isSymbol(before[oi], "(")) {
            std::size_t prev = oi;
            while (prev > 0 && before[prev - 1].kind == TokenKind::Comment)
              --prev;
            if (prev > 0 && before[prev - 1].kind == TokenKind::Word &&
                fold(before[prev - 1].value) == "OVER") {
              insideWindowOver = true;
            }
            break;
          }
        }
        if (insideWindowOver) {
          inOrderByTopLevel = false;
        } else {
          bool sawBy = false;
          for (std::size_t bi = before.size(); bi > 0;) {
            const auto &t = before[--bi];
            if (t.kind == TokenKind::Comment || beforeDepth[bi] != caretDepth)
              continue;
            if (isSymbol(t, ";"))
              break;
            if (t.kind == TokenKind::Word) {
              const auto kw = fold(t.value);
              if (kw == "SELECT") {
                nearestSelectIdx = bi;
                break;
              }
              if (kw == "ORDER" && sawBy) {
                inOrderByTopLevel = true;
              } else if (kw == "GROUP" || kw == "HAVING" || kw == "WHERE" || kw == "FROM" ||
                         kw == "VALUES" || kw == "FETCH" || kw == "LIMIT" || kw == "OFFSET" ||
                         kw == "ON" || kw == "SET") {
                sawBy = false;
              }
              sawBy = (kw == "BY");
            } else {
              sawBy = false;
            }
          }
        }
      }

      if (inOrderByTopLevel) {
        std::set<std::string> emittedColKeys;
        for (const auto &col : columns) {
          if (!col.name.empty())
            emittedColKeys.insert(columnKey(col.name));
        }
        std::vector<std::string> projNames;
        if (cursorQuery && cursorQuery->kind == StatementKind::Select) {
          for (const auto &proj : cursorQuery->projections) {
            if (!proj.alias.empty()) {
              projNames.push_back(proj.alias);
            } else if (proj.expression < cursorQuery->expressions.size()) {
              const auto &pe = cursorQuery->expressions[proj.expression];
              if (pe.kind == ExprKind::Name && !pe.name.empty())
                projNames.push_back(pe.name.back());
            }
          }
        }
        for (const auto &pn : partialProjectionNames)
          projNames.push_back(pn);

        if (projNames.empty() && nearestSelectIdx) {
          const std::size_t selectDepth = beforeDepth[*nearestSelectIdx];
          auto skipComments = [&](std::size_t idx) {
            while (idx < before.size() && before[idx].kind == TokenKind::Comment)
              ++idx;
            return idx;
          };
          std::size_t p = skipComments(*nearestSelectIdx + 1);
          while (p < before.size() && beforeDepth[p] == selectDepth &&
                 before[p].kind == TokenKind::Word) {
            const auto kw = fold(before[p].value);
            if (kw == "ALL" || kw == "DISTINCT" || kw == "DISTINCTROW" ||
                kw == "STRAIGHT_JOIN" || kw == "SQL_CALC_FOUND_ROWS" ||
                kw == "HIGH_PRIORITY") {
              p = skipComments(p + 1);
              continue;
            }
            if (kw == "TOP") {
              p = skipComments(p + 1);
              if (p < before.size() && isSymbol(before[p], "(")) {
                int pd = 1;
                ++p;
                while (p < before.size() && pd > 0) {
                  if (isSymbol(before[p], "(")) ++pd;
                  else if (isSymbol(before[p], ")")) --pd;
                  ++p;
                }
              } else if (p < before.size()) {
                ++p;
              }
              p = skipComments(p);
              if (p < before.size() && wordAt(before, p, "PERCENT"))
                p = skipComments(p + 1);
              if (p < before.size() && wordAt(before, p, "WITH")) {
                p = skipComments(p + 1);
                if (p < before.size() && wordAt(before, p, "TIES"))
                  p = skipComments(p + 1);
              }
              continue;
            }
            if (kw == "FIRST" || kw == "SKIP") {
              p = skipComments(p + 1);
              if (p < before.size())
                p = skipComments(p + 1);
              continue;
            }
            break;
          }

          static const std::set<std::string> nonProjIdentKeywords = {
              "NULL", "TRUE", "FALSE", "END", "CASE", "THEN", "ELSE", "WHEN",
              "FROM", "INTO", "WHERE", "GROUP", "HAVING", "ORDER", "UNION",
              "INTERSECT", "EXCEPT", "MINUS", "AS", "AND", "OR", "NOT", "IS",
              "IN", "BETWEEN", "LIKE", "ASC", "DESC", "NULLS", "FIRST", "LAST"};
          std::optional<Token> itemLastTok;
          for (; p < before.size(); ++p) {
            if (before[p].kind == TokenKind::Comment)
              continue;
            if (beforeDepth[p] < selectDepth)
              break;
            if (beforeDepth[p] == selectDepth) {
              if (isSymbol(before[p], ";"))
                break;
              if (before[p].kind == TokenKind::Word) {
                const auto kw = fold(before[p].value);
                if (kw == "FROM" || kw == "INTO" || kw == "WHERE" || kw == "GROUP" ||
                    kw == "HAVING" || kw == "ORDER" || kw == "UNION" ||
                    kw == "INTERSECT" || kw == "EXCEPT" || kw == "MINUS") {
                  break;
                }
              }
              if (isSymbol(before[p], ",")) {
                if (itemLastTok && ident(*itemLastTok)) {
                  const auto kw = itemLastTok->kind == TokenKind::Word
                                      ? fold(itemLastTok->value)
                                      : std::string{};
                  if (itemLastTok->kind == TokenKind::Identifier ||
                      !nonProjIdentKeywords.count(kw)) {
                    projNames.push_back(itemLastTok->value);
                  }
                }
                itemLastTok.reset();
                continue;
              }
              itemLastTok = before[p];
            }
          }
          if (itemLastTok && ident(*itemLastTok)) {
            const auto kw = itemLastTok->kind == TokenKind::Word
                                ? fold(itemLastTok->value)
                                : std::string{};
            if (itemLastTok->kind == TokenKind::Identifier ||
                !nonProjIdentKeywords.count(kw)) {
              projNames.push_back(itemLastTok->value);
            }
          }
        }

        std::map<std::string, std::size_t> projCounts;
        for (const auto &rawProj : projNames) {
          if (!rawProj.empty())
            ++projCounts[columnKey(rawProj)];
        }
        for (const auto &rawProj : projNames) {
          if (rawProj.empty())
            continue;
          const auto ck = columnKey(rawProj);
          if (projCounts[ck] > 1 || !emittedColKeys.insert(ck).second)
            continue;
          add(rawProj, spelling(rawProj, quotedPrefix), "SELECT projection",
              CompletionKind::Column, 132);
        }
      }
    }

    if (qualifier.empty() && !property) relationAliases(preferred, fullTextColumn);
  }

} // namespace quesail::sql::compiler::completion_detail
