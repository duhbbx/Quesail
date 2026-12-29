// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "completion_internal.hpp"
#include "quesail/sql/compiler/ide_routine_bridge.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "mysql_variables.hpp"
#include "postgres_body_prefix.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::scopes() {
    const auto localBegin = result.replacement.begin - base,
               localEnd = result.replacement.end - base;
    const bool tsqlVariable = dialectMatches(dialect, DialectCompletionTag::SqlServer) && parameterPrefix &&
        !prefix.empty() && prefix.front() == '@';
    // Keep the @ sigil in SET. A bare identifier would parse as a
    // system setting on the left and a column reference on the right.
    const bool mysqlSetVariable = !routineHeader && mysql(dialect) && qualifier.empty() &&
        wordAt(before, 0, "SET") && !prefix.empty() && mySqlSessionVariableSite();
    const auto replacementMarker = tsqlVariable || mysqlSetVariable ? "@" + marker : marker;
    const bool usingSlot = joinColumnSlot();
    locateWildcardExclusion();
    locateDorisReplacement();
    locateDuckDbWildcard();
    unpivotInputClosings=unpivotInputDepth();
    pivotSite=pivotCompletionSite();
    windowOpening=activeWindowOpening();
    windowReference=windowReferenceAtCursor();
    findCaseFrames();
    auto replacementToken = replacementMarker;
    if (mysqlSetVariable && isSymbol(before.back(), ",") && !openColumnList()) {
      // Finish an empty top-level target in the probe only.
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))
        replacementToken += " = NULL";
    }
    if (windowReference==WindowReference::Direct) replacementToken="()";
    if (windowReference==WindowReference::Copy) replacementToken.clear();
    const auto suffix=expressionSuffix();
    if (usingSlot || !suffix.empty()) {
      const bool target=dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !suffix.empty() && suffix.back()==']' &&
                        postgresOpenSubscriptTarget();
      const auto next = nextCompletionToken();
      // Complete an open list in the analysis copy, before a separator or comment.
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Symbol && next->value == ";")) {
        if (usingSlot) replacementToken += ")";
        else {
          replacementToken+=suffix;
          if (target) replacementToken+=" = NULL";
        }
      } else if (!usingSlot && isDorisGrammar(options.language.extension) &&
                 suffix == " AS STRING)" && isSymbol(*next, ")")) {
        // The editor may already have inserted the closing parenthesis.
        replacementToken += " AS STRING";
      } else if (!suffix.empty() && !usingSlot && next->kind==TokenKind::Word &&
                 (fold(next->value)=="FROM" || (target && (fold(next->value)=="WHERE" || fold(next->value)=="RETURNING")))) {
        replacementToken+=suffix;
        if (target) replacementToken+=" = NULL";
      }
    }
    if (unpivotInputClosings) {
      const auto next=nextCompletionToken();
      if (next==tokens.end() || next->kind==TokenKind::End || isSymbol(*next,";")) {
        replacementToken.append(unpivotInputClosings,')');
        if (!dialectMatches(dialect, DialectCompletionTag::Oracle)) replacementToken+=" AS nvd_unpivot_result";
      }
    }
    replacementToken+=pivotCompletionSuffix();
    replacementToken+=sqlServerOutputSuffix();
    replacementToken+=caseRecoverySuffix();
    replacementToken+=distinctOnRecoverySuffix();
    if (options.language.extension == SqlExtension::StarRocks && !before.empty() &&
        wordAt(before, before.size() - 1, "QUALIFY")) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          isSymbol(*next, ";") || isSymbol(*next, ")"))
        replacementToken += " = 1";
    }
    if (wildcardExclusionOpening || dorisReplacementOpening) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || next->kind == TokenKind::End ||
          (next->kind == TokenKind::Word && fold(next->value) == "FROM"))
        replacementToken += ")";
    }
    if (options.language.extension == SqlExtension::ClickHouse) {
      const auto opening = openingParenthesis(before.size());
      if (opening && *opening > 0 && wordAt(before, *opening - 1, "INTERPOLATE")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") ||
            (next->kind == TokenKind::Word && (fold(next->value) == "LIMIT" || fold(next->value) == "OFFSET")))
          replacementToken += ")";
      }
    }
    if (duckDbColumnLiteral || (options.language.extension == SqlExtension::DuckDb &&
        duckDbNameListAt(before, result.replacement.begin))) {
      replacementToken = "'" + marker + "'" + replacementToken.substr(marker.size());
    }
    replacementToken += duckDbWildcardRecovery();
    replacementToken.append(rowFunctionArgumentClosings(), ')');
    // The analysis copy and accepted completion use identical separators.
    // Probe offsets refer to the identifier, edit ranges to the original '*'.
    if (starSpaceBefore) replacementToken.insert(replacementToken.begin(), ' ');
    if (followingClause || starSpaceAfter) replacementToken += ' ';
    const auto probeBegin = result.replacement.begin + std::size_t(starSpaceBefore);
    const auto localProbe = probeBegin - base;
    auto patched = source;
    patched.replace(result.replacement.begin,
                    result.replacement.end - result.replacement.begin, replacementToken);
    const char *documentSuffix = "";
    if (dialectMatches(dialect, DialectCompletionTag::MySql) && result.replacement.end == source.size()) {
      std::size_t closed = 0;
      for (std::size_t i = before.size(); i > 1; --i) {
        const auto &token = before[i-1];
        if (token.kind != TokenKind::Symbol) continue;
        if (token.value == ")") {
          ++closed;
        } else if (token.value == "(") {
          if (closed) {
            --closed;
          } else {
            if (before[i-2].kind == TokenKind::Word && fold(before[i-2].value) == "JSON_TABLE")
              documentSuffix = ", '$' COLUMNS (nvd_json_value INT PATH '$')) AS nvd_json_table";
            break;
          }
        } else if (!closed && (token.value == "," || token.value == ";")) {
          break;
        }
      }
    }
    if (routineHeader) {
      patched += documentSuffix;
      // This suffix exists only in the completion copy. Recover declarations
      // from the partial AST even if the body has no END yet.
      if (!missingBodyDelimiter.empty())
        patched += ";" + missingBodyDelimiter;
      routineSite.offset = probeBegin;
      if (!dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
        if (!before.empty()) {
          const auto &last = before.back();
          // before contains only significant tokens. A comment or line
          // break after END does not change which block is being closed.
          afterRoutineEnd = last.kind == TokenKind::Word && fold(last.value) == "END";
          if (afterRoutineEnd)
            routineSite.offset = last.range.begin;
        }
      }
      NameCompletionProbe probe{probeBegin};
      routine = compileRoutineForCompletion(dialect, std::move(patched), options.language,
                                            catalog, names, probeBegin,
                                            &routineSite, &probe, sqlServerControlBatch);
      applyMySqlRoutineScopeForCompletion(routine, names);
      // As with a schema-bound view, even a source in the current schema
      // needs a two-part spelling. Keep CTEs and table variables local.
      const auto routineSummary = inspectRoutineSummary(routine);
      if (routineSummary.isFunction && routineSummary.isSqlServerSchemaBound)
        probe.sqlServerSchemaBoundModule = true;
      nameSite = std::move(probe);
      if (nameSite.oracleOutputDestination) {
        routineSite.variableTarget = true;
        routineSite.oracleBulkDestination = *nameSite.oracleOutputDestination;
      }
      for (const auto &n : routine.model.nodes)
        if (!n.code.empty())
          programs.push_back(&n.code);
    }
    if (!routineHeader) {
      auto fragment = code;
      fragment.replace(localBegin, localEnd - localBegin, replacementToken);
      fragment += documentSuffix;
      NameCompletionProbe probe{localProbe};
      LanguageOptions probeLanguage = options.language;
      probeLanguage.expectedTokensCursor = localBegin;
      parsed = compileWithNameCompletion(dialect, std::move(fragment), probeLanguage, catalog, names, probe);
      if (auto retry = detail::recoverQueryTail(*parsed, probe)) {
        stop();
        NameCompletionProbe retryProbe{localProbe};
        auto recovered = compileWithNameCompletion(dialect, std::move(*retry), probeLanguage,
                                                   catalog, names, retryProbe);
        if (recovered->syntaxValid && !recovered->model.empty()) {
          parsed = std::move(recovered);
          probe = std::move(retryProbe);
        }
      }
      nameSite = std::move(probe);
    }
    if (parsed && !declarations && !parsed->model.empty()) {
      auto context = std::make_unique<ScriptContext>(dialect, catalog, names);
      bool used = false;
      for (auto root : parsed->model.roots) {
        const auto &q = parsed->model.queries.at(root - 1);
        if (q.origin.end > localBegin)
          continue;
        if (q.ddl || q.package || q.transaction || q.role || q.ext().mysqlHandler || q.ext().mysqlSetTargets || q.ext().mysqlLoadData ||
            q.ext().mysqlFileOutput || q.ext().mysqlSelectInto || q.ext().mysqlExpressionWrites || q.ext().oracleSession || q.ext().oracleDatabaseLink ||
            q.ext().sqlServerSet || q.ext().postgresSearchPath || q.ext().postgresRuntimeSetting || q.ext().postgresNotification ||
            q.ext().postgresRepack || q.ext().postgresReindex || q.ext().postgresPublication || q.ext().postgresSubscription || q.ext().postgresWalWait ||
            q.ext().spannerChangeStream ||
            q.ext().db2Schema || q.ext().db2SetPath || q.ext().db2SetIsolation || q.ext().db2SetLockTimeout || q.ext().firebirdSession ||
            q.kind == StatementKind::Call) {
          if (auto error = context->observe(parsed->model, root)) {
            result.diagnostics.push_back(*error);
            break;
          }
          used = true;
        }
      }
      if (used) {
        names = context->namesAtStatement(std::move(names));
        declarations = std::move(context);
        catalog = declarations.get();
      }
    }
    const auto *ordinary = parsed ? &parsed->model : nullptr;
    if (ordinary && !ordinary->empty())
      programs.push_back(ordinary);
    const ModelProgram *program = nullptr;
    const ModelStatement *chosen = nullptr;
    const ModelExpression *compositeInput = nullptr, *trinoField = nullptr;
    bool oracleRecordMember = false;
    if (locateDorisStruct(routineHeader ? probeBegin : localProbe)) return;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    if (options.language.extension == SqlExtension::ClickHouse) {
      for (const auto *p : programs) {
        for (const auto &q : p->queries) {
          for (const auto &access : q.expressions) {
            stop();
            if (!access.clickHouseOrEmpty().tupleReceiver) continue;
            bool argument = false;
            if (isModelClickHouseTupleElementExpr(access) && access.operands.size() >= 2) {
              const auto &key = q.expressions.at(access.operands[1]);
              argument = access.value == "tupleElement";
              if (argument) {
                if (!isModelNameExpr(key) || key.name.size() != 1 || key.name.front() != identifierMarker) continue;
              } else if (!isModelStringExpr(key) || key.value != identifierMarker) continue;
            } else if (!access.clickHouseOrEmpty().tupleColumnParts || access.name.empty() ||
                       access.name.back() != identifierMarker) continue;
            const auto &receiver = p->types.get(access.clickHouseOrEmpty().tupleReceiver);
            if (!receiver.structured) continue;
            const bool mapPath = access.clickHouseOrEmpty().tupleColumnParts &&
                                 receiver.structured->kind == StructuredTypeKind::Map;
            if (!mapPath && receiver.structured->kind != StructuredTypeKind::Row) continue;
            clickHouseTupleCompletion = receiver.structured;
            clickHouseTupleArgument = argument;
            result.parsedScope = true;
            return;
          }
        }
      }
    }
    if (usingSlot) {
      std::size_t matches = 0;
      for (const auto *p : programs)
        for (const auto &q : p->queries)
          for (const auto &join : q.relations) {
            stop();
            const auto count = std::count(join.usingColumns.begin(), join.usingColumns.end(), identifierMarker);
            if (!count) continue;
            matches += count;
            if (matches == 1) {
              usingQuery = &q;
              usingJoin = &join;
            }
          }
      if (matches != 1) {
        usingQuery = nullptr;
        usingJoin = nullptr;
      }
    }
    if (usingJoin) {
      result.parsedScope = true;
      return;
    }
    for (const auto *p : programs)
      for (const auto &q : p->queries)
        for (const auto &e : q.expressions)
          if (((isModelNameExpr(e) || isModelDb2OrderOfExpr(e) || isModelPostgresCompositeFieldExpr(e) ||
                isModelTrinoRowFieldExpr(e) || isModelOracleRecordFieldExpr(e)) &&
               std::find(e.name.begin(), e.name.end(), identifierMarker) !=
                   e.name.end()) ||
              (isModelParameterExpr(e) && e.value == replacementMarker)) {
            program = p;
            chosen = &q;
            oracleRecordMember = isModelOracleRecordFieldExpr(e);
            trinoField = isModelTrinoRowFieldExpr(e) || e.dialectOrEmpty().trinoRowColumnParts ? &e : nullptr;
            compositeInput = (oracleRecordMember || isModelPostgresCompositeFieldExpr(e))
                ? &q.expressions.at(e.operands.front()) : nullptr;
            expressionSlot = true;
            if (dialectMatches(dialect, DialectCompletionTag::Oracle)) oracleSequenceCursor = std::size_t(&e - q.expressions.data());
            break;
          }
    if (!chosen)
      for (const auto *p : programs)
        for (const auto &q : p->queries) {
          const auto at = p == ordinary ? localProbe : probeBegin;
          const auto inMySqlLock = dialectMatches(dialect, DialectCompletionTag::MySql) && nameSite.kind == NameCompletionKind::LockRelation &&
              std::any_of(q.rowLocks.begin(), q.rowLocks.end(), [&](const auto &lock) {
                return lock.origin.begin <= at && at <= lock.origin.end;
              });
          if (((q.origin.begin <= at && q.origin.end >= at) || inMySqlLock) &&
            (!chosen || q.origin.end - q.origin.begin <
                            chosen->origin.end - chosen->origin.begin)) {
            program = p;
            chosen = &q;
          }
        }
    if (chosen && nameSite.sqlServerCursorUpdateColumns && chosen->ext().sqlServerCursor && chosen->source)
      chosen = &program->at(chosen->source - 1);
    cursorQuery = chosen;
    if (dialectMatches(dialect, DialectCompletionTag::Db2) && chosen && program &&
        (nameSite.db2OrderSite == Db2OrderSite::Key || nameSite.db2OrderSite == Db2OrderSite::Designator) &&
        chosen->kind == StatementKind::Select && !chosen->setOperation && !chosen->valuesQuery) {
      // ORDER OF consumes a correlation name, not columns and not unrelated
      // catalog tables. An alias hides its source even if the CTE is in scope.
      for (const auto &entry : chosen->scope.tables) {
        stop();
        const auto &table = chosen->tables.at(entry.table);
        if (!entry.name.empty() &&
            db2OrderSource(*program, table, options.language.extension, nameSite.db2WindowOrder) ==
                Db2OrderSource::Ordered)
          db2OrderDesignators.push_back(entry.name);
      }
    }
    // CTE bodies and set operands are independent query scopes. A partially
    // typed table is still the completion marker, so set.recursive alone cannot
    // tell us that the cursor is at a legal self-reference site.
    if (chosen && qualifier.empty() && std::any_of(chosen->tables.begin(), chosen->tables.end(),
        [&](const auto &table) { return table.name.size() == 1 && table.name.front() == identifierMarker; })) {
      const bool pg = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && options.language.extension == SqlExtension::None;
      const auto mayReferenceSelf = [&] {
        if (!pg) return true;
        const auto nullable = detail::nullableJoinInputs(*chosen, [&] { stop(); });
        for (std::size_t i = 0; i < chosen->tables.size(); ++i) {
          const auto &input = chosen->tables[i];
          if (input.name.size() == 1 && input.name.front() == identifierMarker) return !nullable[i];
        }
        return false;
      };
      const auto offerSelf = [&](const std::string &name, QueryId id, bool recursive, bool aliases) {
        if (!id || id > program->queries.size()) return;
        const auto &body = program->queries[id - 1];
        if (!body.setOperation || body.setOperation->right != chosen->id || body.setOperation->recursive ||
            !detail::allowsRecursiveStep(dialect, options.language.extension, recursive, aliases, *body.setOperation))
          return;
        if (!body.ctes.empty() && (!pg || std::any_of(body.ctes.begin(), body.ctes.end(),
              [&](const auto &nested) { return nested.name == name; }))) return;
        if (pg && std::any_of(chosen->ctes.begin(), chosen->ctes.end(),
              [&](const auto &nested) { return nested.name == name; })) return;
        if (mayReferenceSelf()) nameSite.ctes.push_back(name);
      };
      for (const auto &owner : program->queries) {
        stop();
        for (const auto &cte : owner.ctes)
          offerSelf(cte.name, cte.query, owner.recursiveWith, !cte.columns.empty());
        if (pg && owner.ddl && owner.ddl->postgresRecursiveView && !owner.ddl->name.empty())
          offerSelf(owner.ddl->name.back(), owner.source, true, true);
      }
    }
    if (oracleSequenceCursor && chosen && program && chosen->kind == StatementKind::Select) {
      // A scalar subquery or one arm of a set operation is not an
      // independent projection. Mirror the direct INSERT/CTAS sources.
      for (const auto rootId : program->roots) {
        stop();
        const auto &root = program->at(rootId - 1);
        if (rootId == chosen->id || (root.source == chosen->id && detail::oracleSequenceSource(root))) {
          oracleSequenceProjection = true;
          break;
        }
      }
    }
    if (chosen && program && expressionSlot && options.snippets && prefix.empty() && !before.empty() &&
        before.back().kind == TokenKind::Symbol &&
        postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) != PostgresDistance::None) {
      const bool bits = postgresDistanceOperator(program->sourceProfile(*chosen), before.back().value) ==
                        PostgresDistance::BitVector;
      for (const auto &op : chosen->expressions) {
        stop();
        if (!isModelBinaryExpr(op) || op.value != before.back().value || op.operands.size() != 2) continue;
        const auto &right = chosen->expressions.at(op.operands.back());
        if (!isModelNameExpr(right) || right.name.size() != 1 || right.name.front() != identifierMarker) continue;
        const auto &left = chosen->expressions.at(op.operands.front());
        auto type = program->types.get(left.sqlType);
        if (left.binding && !type.length && left.binding->scope && left.binding->scope <= program->queries.size()) {
          const auto &binding = *left.binding;
          const auto &tables = program->at(binding.scope - 1).tables;
          if (binding.table < tables.size()) {
            const auto &table = tables[binding.table].definition;
            if (table && binding.column < table->columns.size() && table->columns[binding.column].sqlType)
              type = *table->columns[binding.column].sqlType;
          }
        }
        if (options.language.extension == SqlExtension::CockroachDb && !postgresNativeType(type, "vector"))
          break;
        const auto kind = postgresVectorKind(type);
        if (kind != PostgresVectorKind::None && bits == (kind == PostgresVectorKind::Bit)) {
          distanceKind = kind;
          distanceWidth = type.length;
        }
        break;
      }
    }
    if (trinoField && chosen && program && !trinoField->name.empty() &&
        trinoField->name.back() == identifierMarker) {
      SqlType receiver;
      if (isModelTrinoRowFieldExpr(*trinoField)) {
        receiver = program->types.get(chosen->expressions.at(trinoField->operands.front()).sqlType);
      } else {
        const auto *binding = trinoField->binding ? &*trinoField->binding :
            trinoField->extraOrEmpty().coalescedBindings.empty() ? nullptr : &trinoField->extraOrEmpty().coalescedBindings.front();
        if (binding) {
          const auto &table = program->at(binding->scope - 1).tables.at(binding->table).definition;
          if (table) {
            const auto &column = table->columns.at(binding->column);
            if (column.sqlType) receiver = *column.sqlType;
          }
        }
        for (std::size_t i = trinoField->dialectOrEmpty().trinoRowColumnParts; i + 1 < trinoField->name.size(); ++i) {
          if (receiver.arrayDimensions || !receiver.structured ||
              receiver.structured->kind != StructuredTypeKind::Row) break;
          const auto &row = *receiver.structured;
          const auto key = asciiUpper(trinoField->name[i]);
          std::optional<std::size_t> field;
          bool ambiguous = false;
          for (std::size_t j = 0; j < row.names.size(); ++j) {
            stop();
            if (asciiUpper(row.names[j]) != key) continue;
            ambiguous = field.has_value();
            field = j;
            if (ambiguous) break;
          }
          if (!field || ambiguous) { receiver = {}; break; }
          auto next = row.fields[*field];
          receiver = std::move(next);
        }
      }
      if (!receiver.arrayDimensions && receiver.structured && receiver.structured->kind == StructuredTypeKind::Row)
        trinoRowCompletion = std::move(receiver.structured);
    }
    if (nameSite.sqlServerMethodReceiver && chosen && program) {
      const auto range = *nameSite.sqlServerMethodReceiver;
      for (const auto &expression : chosen->expressions) {
        if (expression.origin.begin != range.begin || expression.origin.end != range.end) continue;
        sqlServerInstanceMethod = sqlServerMethodOwner(program->types.get(expression.sqlType).opaqueName);
        if (sqlServerInstanceMethod) break;
      }
    } else if (nameSite.sqlServerXmlWriteMethod && chosen && chosen->ext().sqlServerScalarAssignment) {
      const auto &assignment = *chosen->ext().sqlServerScalarAssignment;
      const auto &context = chosen->context;
      const SqlType *type = nullptr;
      if (assignment.localSymbol) {
        const auto local = std::find_if(context.localSymbols().begin(), context.localSymbols().end(), [&](const auto &binding) {
          return binding.symbol == assignment.localSymbol;
        });
        if (local != context.localSymbols().end()) type = local->sqlType.get();
      } else if (const auto index = sqlServerScalarIndex(context, assignment.variable.name)) {
        type = context.sqlServerScalars->at(*index).type.get();
      }
      if (type) sqlServerInstanceMethod = sqlServerMethodOwner(type->opaqueName);
    }
    if (compositeInput) {
      compositeFieldSite = punctuationCompletion = true;
      const auto field = [&](const std::string &name) {
        stop();
        add(name, spelling(name, quotedPrefix), oracleRecordMember ? "PL/SQL record field" : "composite field",
            CompletionKind::Column, 152);
      };
      if (oracleRecordMember) {
        const auto &input = *compositeInput;
        auto shape = input.oracleOrEmpty().subscriptReceiver ? input.oracleOrEmpty().subscriptReceiver->elementRecord
            : findProceduralRecordField(input.extraOrEmpty().localRecord, input.name.begin(), input.name.end()).nested;
        const auto at = program == ordinary ? localProbe : probeBegin;
        const bool bulkSelect = !chosen->ext().oracleBulkSelectInto.empty();
        const auto &targets = bulkSelect ? chosen->ext().oracleBulkSelectInto : chosen->returningInto;
        const bool bulkRoutineDestination = routineSite.variableTarget && routineSite.oracleBulkDestination;
        const bool returningDestination = bulkRoutineDestination || std::any_of(targets.begin(), targets.end(),
            [&](ExprId id) {
              const auto span = chosen->expressions.at(id).origin;
              return span.begin <= at && at < span.end;
            });
        const bool writable = !returningDestination || !input.localSymbol ||
            isRoutineLocalSymbolWritable(routine, input.localSymbol, {dialect, options.language.extension});
        const auto bulkCollection = [](const auto &collection) {
          return collection && (collection->index.family == TypeFamily::Unknown ||
                                collection->index.family == TypeFamily::Integer);
        };
        if (shape) {
          result.truncated |= shape->columns.size() > options.maxCatalogEntries;
          for (std::size_t i = 0; writable && i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i) {
            const auto &column = shape->columns[i];
            if (column.hidden) continue;
            if (returningDestination && (bulkRoutineDestination || bulkSelect || chosen->ext().oracleBulkReturning) &&
                !bulkCollection(column.oracleCollection)) {
              if (!shape->nestedRecords) continue;
              const auto record = shape->nestedRecords->find(column.name);
              if (record == shape->nestedRecords->end() || !record->second ||
                  !std::all_of(record->second->columns.begin(), record->second->columns.end(), [&](const auto &member) {
                    return bulkCollection(member.oracleCollection);
                  }))
                continue;
            }
            field(column.name);
          }
        }
      } else if (isModelRowExpr(*compositeInput)) {
        const auto count = compositeInput->operands.size();
        result.truncated |= count > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(count, options.maxCatalogEntries); ++i)
          field("f" + std::to_string(i + 1));
      } else if (const auto *shape = postgresCompositeDefinition(*program, *compositeInput, options.language)) {
        result.truncated |= shape->columns.size() > options.maxCatalogEntries;
        for (std::size_t i = 0; i < std::min(shape->columns.size(), options.maxCatalogEntries); ++i)
          if (!shape->columns[i].hidden) field(shape->columns[i].name);
      }
    }
    if (chosen && program == ordinary && ordinary && dialectMatches(dialect, DialectCompletionTag::MySql) &&
        std::any_of(ordinary->roots.begin(), ordinary->roots.end(), [&](auto id) {
          const auto &root = ordinary->at(id - 1);
          return root.ext().mysqlExplain && root.ext().mysqlExplain->schema && root.origin.begin < chosen->origin.begin &&
                 chosen->origin.end <= root.origin.end;
        })) {
      names.database = chosen->context.database;
      names.schema = chosen->context.schema;
    }
    std::map<std::string, std::size_t> shadowed;
    // SQLite can match an outer alias/column pair if the nearer relation
    // lacks the typed field. For a bare dot, keep the nearest list concise.
    bool sqliteLookup = dialectMatches(dialect, DialectCompletionTag::Sqlite) && qualifier.size() == 1 && !prefix.empty();
    std::size_t sqliteDepth = 0;
    std::size_t ancestors = 0;
    const std::vector<std::size_t> *visibleParent = nullptr;
    if (chosen && program != ordinary)
      routineQueryContext = &chosen->context;
    const auto at = program == ordinary ? localProbe : probeBegin;
    if (chosen && program && options.language.extension == SqlExtension::ClickHouse &&
        expressionSlot && qualifier.empty()) {
      // A CTE body has its own relation scope but can see preceding scalar
      // declarations in its enclosing WITH. Never reach into a sibling.
      for (const auto &query : program->queries) {
        stop();
        if (at < query.origin.begin || at >= query.origin.end) continue;
        for (const auto &item : query.ext().clickHouseScalars) {
          stop();
          if (item.origin.end > at) break;
          if (clickHouseAliases.size() >= options.maxCatalogEntries) {
            result.truncated = true;
            break;
          }
          clickHouseAliases.push_back(item.name);
        }
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && routineQueryContext)
      oracleCollectionIndexSite = std::any_of(chosen->expressions.begin(), chosen->expressions.end(), [&](const auto &e) {
        if (!e.oracleOrEmpty().collectionSubscript) return false;
        const auto span = chosen->expressions.at(e.operands.back()).origin;
        return span.begin <= at && at < span.end;
      });
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && chosen) findOracleMacroOperand(*chosen, at);
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && chosen) {
      const auto covers=[&](const auto &projection) {
        const auto &range=chosen->expressions.at(projection.expression).origin;
        return range.begin<=at && at<range.end;
      };
      sqlServerOutput=std::any_of(chosen->returning.begin(),chosen->returning.end(),covers);
      if (!sqlServerOutput && chosen->ext().outputInto) {
        const auto &projections=chosen->ext().outputInto->projections;
        sqlServerOutput=std::any_of(projections.begin(),projections.end(),covers);
      }
    }
    std::vector<std::size_t> joinTables;
    const std::vector<std::size_t> noArgumentTables;
    bool joinScope = false, h2Argument = false, pageScope = false;
    std::set<std::string> blockedPageAliases;
    const bool pageRules = hasFeatureGrammar({dialect, options.language.extension},
                                             SqlFeature::PostgresPaginationScope);
    for (auto *q = chosen;
         q && ancestors++ < options.language.limits.nesting;) {
      result.parsedScope = true;
      const bool insideReturning = q->ext().postgresReturning && q->ext().postgresReturning->origin.begin <= at &&
                                   at <= q->ext().postgresReturning->origin.end;
      postgresMergeReturning |= insideReturning && q->kind == StatementKind::Merge;
      const bool oracleOutput = dialectMatches(dialect, DialectCompletionTag::Oracle) && options.language.extension == SqlExtension::None &&
          std::any_of(q->returning.begin(), q->returning.end(), [&](const auto &projection) {
            const auto span = q->expressions.at(projection.expression).origin;
            return span.begin <= at && at < span.end;
          });
      oracleReturningProjection |= oracleOutput;
      // Target lists are completed separately. A branch expression (including
      // an enclosing branch of a correlated subquery) sees only existing rows.
      auto mergeMatch = MergeMatch::Matched;
      if (q->kind == StatementKind::Merge && q->targetTable) {
        for (const auto &clause : q->mergeClauses) {
          if (clause.origin.begin <= at && at < clause.origin.end) {
            mergeMatch = clause.match;
            break;
          }
        }
      }
      const bool oracleMergeOutput = oracleOutput && q->kind == StatementKind::Merge && q->targetTable;
      const auto pageBound = [&](ExprId id) {
        if (!id) return false;
        const auto span = q->expressions.at(id).origin;
        return span.begin <= at && at < span.end;
      };
      const bool boundsThisQuery = pageRules && (pageBound(q->limit) || pageBound(q->offset));
      if (boundsThisQuery) {
        pageScope = true;
        if (q == chosen) postgresPageExpression = true;
      }
      const auto *visibleHere = visibleParent;
      if (q == chosen) {
        for (const auto &table : q->tables) {
          const auto coversArgument = [&](ExprId id) {
            const auto range = q->expressions.at(id).origin;
            return range.begin <= at && at <= range.end;
          };
          const auto setArg = [&](const std::vector<std::size_t> *tbls, bool h2 = false) {
            visibleHere = tbls;
            rowSourceArgument = true;
            h2Argument |= h2;
          };
          if (table.sqliteJsonWalk && std::any_of(table.sqliteJsonWalk->arguments.begin(), table.sqliteJsonWalk->arguments.end(), coversArgument)) {
            rowSourceArgument = true; break;
          }
          if (table.snowflakeFlatten && coversArgument(table.snowflakeFlatten->syntax.input)) { setArg(&table.snowflakeFlatten->argumentTables); break; }
          if (table.h2RowFunction && std::any_of(table.h2RowFunction->arguments.begin(), table.h2RowFunction->arguments.end(), coversArgument)) { setArg(&noArgumentTables, true); break; }
          if (table.trinoUnnest && std::any_of(table.trinoUnnest->syntax.arguments.begin(), table.trinoUnnest->syntax.arguments.end(), coversArgument)) { setArg(&table.trinoUnnest->argumentTables); break; }
          if (table.postgresJsonTable && (coversArgument(table.postgresJsonTable->document) ||
              std::any_of(table.postgresJsonTable->passing.begin(), table.postgresJsonTable->passing.end(),
                          [&](const auto &argument) { return coversArgument(argument.value); }))) { setArg(&table.postgresJsonTable->argumentTables); break; }
          if (table.jsonTable && coversArgument(table.jsonTable->document)) { setArg(&table.jsonTable->documentTables); break; }
          if (table.oracleRowSource) {
            const auto &row = *table.oracleRowSource;
            const auto &input = q->expressions.at(row.syntax.value);
            const bool inside = isModelCallExpr(input)
                ? std::any_of(input.operands.begin(), input.operands.end(), coversArgument)
                : coversArgument(row.syntax.value);
            if (inside) { setArg(&row.argumentTables); break; }
          }
          if (table.postgresTableFunction && std::any_of(table.postgresTableFunction->members.begin(), table.postgresTableFunction->members.end(), [&](const auto &member) {
                const auto &actuals = q->expressions.at(member.call).operands;
                return std::any_of(actuals.begin(), actuals.end(), coversArgument);
              })) { setArg(&table.postgresTableFunction->argumentTables); break; }
          if (table.sqlServerFunction && std::any_of(table.sqlServerFunction->arguments.begin(), table.sqlServerFunction->arguments.end(), coversArgument)) { setArg(&table.sqlServerFunction->argumentTables); break; }
        }
      }
      if (q == chosen && !rowSourceArgument && !boundsThisQuery) {
        visibleJoinRoot = q->from;
        for (std::size_t i = 0; i < q->relations.size(); ++i) {
          stop();
          const auto condition = q->relations[i].condition;
          if (!condition) continue;
          const auto range = q->expressions.at(condition).origin;
          if (range.begin > at || range.end <= at) continue;
          // Only this join subtree is visible in its ON predicate.
          visibleJoinRoot = RelationId(i + 1);
          joinTables = relationLeaves(*q, visibleJoinRoot, [this] { stop(); });
          visibleHere = &joinTables;
          joinScope = true;
          break;
        }
      }
      for (std::size_t i = 0; i < q->tables.size(); ++i) {
        if ((mergeMatch == MergeMatch::NotMatchedTarget && q->targetTable == i) ||
            (mergeMatch == MergeMatch::NotMatchedSource && q->targetTable != i)) continue;
        if (oracleMergeOutput && i != *q->targetTable) continue;
        if (visibleHere && std::find(visibleHere->begin(), visibleHere->end(), i) == visibleHere->end())
          continue;
        const auto &t = q->tables[i];
        if (t.rowVersion && !insideReturning) continue;
        if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) {
          const bool inOutput=q==chosen && sqlServerOutput;
          if ((t.pseudo && (t.alias=="inserted" || t.alias=="deleted") && !inOutput) ||
              (inOutput && q->targetTable==i)) continue;
        }
        bool incomingRow = false;
        if (t.pseudo && !q->conflicts.empty()) {
          bool fromConflict = false, inAction = false;
          for (const auto &arm : q->conflicts) {
            stop();
            if (arm.incomingTable != i) continue;
            fromConflict = true;
            incomingRow = !arm.rowAlias.empty(); // MySQL also exposes unqualified incoming columns.
            inAction |= arm.actionRange.end && arm.actionRange.begin <= at && at <= arm.actionRange.end;
          }
          if (fromConflict && q == chosen && !inAction) continue;
        }
        const auto alias =
            t.alias.empty() ? (t.name.empty() ? std::string{} : t.name.back())
                            : t.alias;
        // A bound can contain a SELECT with its own FROM. Skip only the
        // rows being counted, retaining shadowing against more distant rows.
        if (boundsThisQuery) {
          if (!alias.empty()) blockedPageAliases.insert(relationKey(alias));
          continue;
        }
        if (!blockedPageAliases.empty() && blockedPageAliases.count(relationKey(alias))) continue;
        // Anonymous derived tables contribute their output columns. They
        // neither declare a qualifier nor shadow another anonymous source.
        if (alias.empty() && ((t.query && t.definition) || (q == chosen && q->ext().oracleMultiInsert && t.pseudo))) {
          visible.push_back({{}, t, false, ancestors - 1});
          continue;
        }
        if (alias.empty() || alias == identifierMarker) continue;
        const auto shortName = relationKey(alias);
        const bool sqliteMatch = sqliteLookup && shortName == relationKey(qualifier.front());
        if (qualifier.size() == 2 && shortName == relationKey(qualifier.back())) {
          const auto owner = detail::baseTableOwner(dialect, options.language.extension, t);
          if (!owner.empty() && relationKey(std::string(owner)) != relationKey(qualifier.front())) continue;
        }
        const auto [prior, fresh] = shadowed.emplace(shortName, visible.size());
        VisibleRelation next{alias, t, incomingRow, ancestors - 1};
        if (!fresh && !distinguishSources(visible[prior->second], next)) {
          if (!sqliteMatch || ancestors <= sqliteDepth) continue;
          prior->second = visible.size();
        }
        if (sqliteMatch) {
          sqliteDepth = ancestors;
          if (!t.definition || !t.definition->complete) sqliteLookup = false;
        }
        visible.push_back(std::move(next));
      }
      for (const auto &cte : q->ctes)
        if (cte.query && cte.query <= program->queries.size() &&
            program->queries[cte.query - 1].origin.end < at)
          ctes.push_back(cte.name);
      if (h2Argument || !q->scope.parent || *q->scope.parent == 0 ||
          *q->scope.parent > program->queries.size())
        break;
      visibleParent = q->scope.parentTables ? &*q->scope.parentTables : nullptr;
      q = &program->queries[*q->scope.parent - 1];
    }
    if (chosen && chosen->inspection) return;
    // Unified single-source CST + ScopeResolver backbone for unfinished/routine queries.
    if (!rowSourceArgument && !joinScope && !pageScope && !nameSite.postgresPaginationValue)
      visible.empty() ? cstScopeFallback() : supplementCstScope();
    detectJsonOperatorSite();
    resolveGenericRowCompletion();
  }

} // namespace quesail::sql::compiler::completion_detail
