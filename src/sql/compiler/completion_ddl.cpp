#include "completion_internal.hpp"
#include "mysql_variables.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::ifStatementCompletion() {
    const auto after = skipHorizontal(result.replacement.end);
    const bool lineEnd = after == source.size() || source[after] == '\n' || source[after] == '\r';
    if (!options.snippets || !lineEnd) {
      add("IF", after == result.replacement.end ? "IF " : "IF",
          "procedural IF statement", CompletionKind::Keyword, 170);
      return;
    }
    const auto begin = result.replacement.begin;
    const auto newline = begin ? source.find_last_of("\r\n", begin - 1) : std::string::npos;
    const auto eol = after < source.size() ? after : newline;
    const std::string lineBreak = eol == std::string::npos ? "\n" :
        source[eol] == '\r' ? (source.compare(eol, 2, "\r\n") == 0 ? "\r\n" : "\r") :
        (eol && source[eol - 1] == '\r' ? "\r\n" : "\n");
    const auto line = newline == std::string::npos ? 0 : newline + 1;
    const auto indent = source.substr(line, skipHorizontal(line) - line);
    if (dialect == Dialect::Firebird)
      add("IF", "IF (condition) THEN" + lineBreak + indent + "BEGIN" + lineBreak +
                    indent + "  " + lineBreak + indent + "END",
          "procedural IF statement", CompletionKind::Snippet, 170, 4, 9);
    else
      add("IF", "IF condition THEN" + lineBreak + indent + "  " + lineBreak + indent + "END IF;",
          "procedural IF statement", CompletionKind::Snippet, 170, 3, 9);
  }

auto Completer::lookupDefinition(const VisibleRelation &relation) -> std::optional<TableDefinition> {
    if (relation.table.sqlServerTableVariable || relation.table.oracleDatabaseLink) return {};
    if (names.cockroachTransactionTimestamp || (cursorQuery && cursorQuery->context.cockroachHistoricalRead))
      return {};
    if (catalog && !(sqlServerOutput && relation.table.pseudo)) {
      if (relation.table.informixLocation) {
        if (relation.table.informixLocation->server) return {};
        auto lookup = names;
        if (relation.table.informixLocation->database) lookup.database = *relation.table.informixLocation->database;
        return catalog->findTable(lookup, relation.table.name);
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym))
        return ScriptContext::resolveOracleRelationIn(*catalog, names, relation.table.name).table;
      if (dialect == Dialect::SQLServer && relation.table.name.size() == 3 && relation.table.name[1].empty()) {
        const auto resolved = sqlServerRelationCatalogName(relation.table.name, names, catalog);
        if (resolved.empty()) return {};
        return catalog->findTable(names, resolved);
      }
      return catalog->findTable(names, relation.table.name);
    }
    return {};
  }

auto Completer::joinFields(const ModelStatement &query, RelationId id,
                                       std::size_t &inspected, std::size_t depth) -> std::optional<JoinFields> {
    stop();
    if (!id || id > query.relations.size() || depth >= options.language.limits.nesting)
      return {};
    const auto &relation = query.relations[id - 1];
    if (!relation.left) {
      const auto &table = query.tables.at(relation.table);
      if (!table.definition || !table.definition->complete) return {};
      JoinFields fields;
      for (const auto &column : table.definition->columns) {
        stop();
        if (++inspected > options.maxCatalogEntries) {
          result.truncated = true;
          return {};
        }
        auto field = fields.try_emplace(joinColumnKey(column.name), JoinField{&column, 0}).first;
        ++field->second.count;
      }
      return fields;
    }
    auto left = joinFields(query, relation.left, inspected, depth + 1);
    if (!left) return {};
    auto right = joinFields(query, relation.right, inspected, depth + 1);
    if (!right) return {};
    std::set<std::string> merged;
    for (const auto &name : relation.usingColumns) merged.insert(joinColumnKey(name));
    for (const auto &[name, field] : *right) {
      stop();
      const auto [existing, fresh] = left->try_emplace(name, field);
      if (fresh) continue;
      auto &other = existing->second;
      const bool natural = relation.natural && (dialect != Dialect::SQLite ||
          (!other.definition->hidden && !field.definition->hidden));
      if ((natural || merged.count(name)) && other.count == 1 && field.count == 1)
        other.merged = true;
      else
        other.count += field.count;
    }
    return left;
  }

void Completer::mergedJoinColumns(const std::set<std::string> &locals) {
    if (!cursorQuery || !visibleJoinRoot || cursorQuery->kind != StatementKind::Select ||
        std::none_of(cursorQuery->relations.begin(), cursorQuery->relations.end(), [](const auto &join) {
          return join.natural || !join.usingColumns.empty();
        })) return;
    std::size_t inspected = 0;
    const auto fields = joinFields(*cursorQuery, visibleJoinRoot, inspected);
    if (!fields) return;
    for (const auto &entry : *fields) {
      stop();
      const auto &field = entry.second;
      if (!field.merged || field.count != 1) continue;
      const auto &label = field.definition->name;
      if (!locals.count(key(label)))
        add(label, spelling(label, quotedPrefix), "merged join column", CompletionKind::Column,
            mysql(dialect) ? 134 : 131);
    }
  }

void Completer::joinColumns() {
    std::size_t inspected = 0;
    auto left = joinFields(*usingQuery, usingJoin->left, inspected);
    auto right = joinFields(*usingQuery, usingJoin->right, inspected);
    if (!left || !right) return;
    std::set<std::string> used;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    for (const auto &name : usingJoin->usingColumns)
      if (name != identifierMarker) used.insert(joinColumnKey(name));
    for (const auto &[name, field] : *left) {
      stop();
      auto match = right->find(name);
      if (field.count != 1 || match == right->end() || match->second.count != 1 || used.count(name))
        continue;
      const auto &label = field.definition->name;
      add(label, spelling(label, quotedPrefix), "column on both sides of the join",
          CompletionKind::Column, 130);
    }
  }

auto Completer::db2OlapSite() -> bool {
    // A nested SELECT starts a new scope, even inside an outer OLAP argument.
    // Prefer the query containing the probe. Only inspect expressions on its
    // path, never an unrelated window or an enclosing query's expressions.
    if (cursorQuery) {
      if (cursorQuery->kind != StatementKind::Select) return false;
      const auto at = routineQueryContext ? result.replacement.begin : result.replacement.begin - base;
      std::vector<ExprId> pending;
      const auto available = [&](ExprId root) {
        stop();
        if (!root) return false;
        const auto &top = cursorQuery->expressions.at(root);
        if (at < top.origin.begin || at >= top.origin.end) return false;
        pending.push_back(root);
        while (!pending.empty()) {
          stop();
          const auto &expr = cursorQuery->expressions.at(pending.back());
          pending.pop_back();
          if (at < expr.origin.begin || at >= expr.origin.end) continue;
          if (expr.origin.begin == at && (expr.kind == ExprKind::Name || expr.kind == ExprKind::Call ||
                                          expr.kind == ExprKind::Window))
            return true;
          if (expr.kind == ExprKind::Window) continue;
          const auto kind = callKind(expr, dialect);
          if (kind == RoutineKind::Window || kind == RoutineKind::Aggregate) continue;
          pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
        }
        return false;
      };
      for (const auto &projection : cursorQuery->projections)
        if (available(projection.expression)) return true;
      for (const auto &key : cursorQuery->orderBy)
        if (available(key.expression)) return true;
      return false;
    }
    // Incomplete SQL may not yield a query yet. Walk only the active block.
    std::size_t depth = 0;
    for (auto i = before.size(); i > 0;) {
      if ((i & 63u) == 0) stop();
      const auto &t = before[--i];
      if (isSymbol(t, ")")) { ++depth; continue; }
      if (isSymbol(t, "(")) {
        if (depth) { --depth; continue; }
        if (!i || before[i - 1].kind != TokenKind::Word) continue;
        const auto owner = fold(before[i - 1].value);
        if (owner == "OVER") return false;
        if (i >= 2 && isSymbol(before[i - 2], ".")) continue;
        const auto op = builtinOperator(dialect, {owner}, {false}, 0);
        if (op && (op->kind == RoutineKind::Window || op->kind == RoutineKind::Aggregate))
          return false;
        continue;
      }
      if (depth || t.kind != TokenKind::Word) continue;
      const auto keyword = fold(t.value);
      if (keyword == "SELECT") return true;
      if (keyword == "ORDER" && wordAt(before, i + 1, "BY")) return !windowOpening;
      if (keyword == "WHERE" || keyword == "HAVING" || keyword == "GROUP" || keyword == "ON" ||
          keyword == "FROM" || keyword == "VALUES" || keyword == "FETCH") return false;
    }
    return false;
  }

void Completer::functions(Invocation site) {
    if (dialect == Dialect::SQLServer && parameterPrefix && site == Invocation::Expression &&
        !prefix.empty() && prefix.front() == '@' && prefix.compare(0, 2, "@@") != 0) return;
    if (oracleCollectionMembers(site)) return;
    const bool tableValued = site == Invocation::RowSource;
    const bool procedure = site == Invocation::Procedure || (tableValued && dialect == Dialect::Firebird);
    const bool trigger = site == Invocation::TriggerFunction;
    const bool eventTrigger = site == Invocation::EventTriggerFunction;
    const bool bareCall = dialect == Dialect::SQLServer && (procedure || site == Invocation::ExecuteScalar);
    const bool opened = openingParenthesisFollows();
    if (site == Invocation::Expression && sqlServerTriggerBody() && !routine.ast.sqlServerTrigger->events.empty() &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("COLUMNS_UPDATED", opened ? "COLUMNS_UPDATED" : "COLUMNS_UPDATED()", "trigger change mask",
          CompletionKind::Function, 132);
    if (dialect == Dialect::Teradata && site == Invocation::Expression && qualifier.empty() &&
        !quotedPrefix && cursorQuery && cursorQuery->teradataSample)
      add("SAMPLEID", "SAMPLEID", "Teradata sample number", CompletionKind::Keyword, 136);
    if (dialect == Dialect::Trino && site == Invocation::Expression && qualifier.empty() && !quotedPrefix) {
      add("CURRENT_PATH", "CURRENT_PATH", "current SQL path", CompletionKind::Function, 90);
      if (featureStatus(dialect, options.language, SqlFeature::TrinoCurrentNamespace) == FeatureStatus::Available) {
        add("CURRENT_CATALOG", "CURRENT_CATALOG", "current catalog", CompletionKind::Function, 90);
        add("CURRENT_SCHEMA", "CURRENT_SCHEMA", "current schema", CompletionKind::Function, 90);
      }
    }
    if (postgresMergeReturning && !procedure && !tableValued && qualifier.empty() && !quotedPrefix) {
      add("MERGE_ACTION", opened ? "MERGE_ACTION" : "MERGE_ACTION()",
          "write action for this row", CompletionKind::Function, 135);
    }
    if (site == Invocation::Expression && expect == Expect::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      if (const auto expected = expectedComparisonType();
          expected && (expected->family == TypeFamily::Date ||
                       expected->family == TypeFamily::Timestamp ||
                       expected->family == TypeFamily::Time)) {
        const int prio = prefix.empty() ? 155 : 138;
        add("CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", "current date and time", CompletionKind::Function, prio);
        if (expected->family == TypeFamily::Date)
          add("CURRENT_DATE", "CURRENT_DATE", "current date", CompletionKind::Function, prio + 1);
      }
    }
    auto call = [&](const std::string &label, const std::string &name,
                    const std::string &detail, CompletionKind kind,
                    int priority, std::string_view comment = {}) {
      const bool parentheses = bareCall || opened;
      add(label, name + (parentheses ? "" : "()"), detail, kind, priority,
          parentheses ? name.size() : name.size() + 1, 0, result.replacement, {}, comment);
    };
    if (nameSite.mysqlIndexExpression) {
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
            featureStatus(dialect, options.language, SqlFeature::MySqlExpressionIndex) == FeatureStatus::Available) {
          if (nameSite.mysqlIndexCastInput) {
            call("JSON_EXTRACT", "JSON_EXTRACT", "从 JSON 文档提取索引值", CompletionKind::Function, 151);
            call("JSON_KEYS", "JSON_KEYS", "提取 JSON 对象的键数组", CompletionKind::Function, 142);
          }
          // Immediately after CASE both WHEN and a simple selector are legal.
          if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "WHEN")
            grammarKeyword("WHEN", "CASE WHEN", 150);
          call("IF", "IF", "IF(条件, 命中值, 其他值)", CompletionKind::Function, 141);
          if (!opened) {
            const auto next = nextCompletionToken();
            const bool when = next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == "WHEN";
            grammarKeyword(when ? "CASE" : "CASE WHEN ", "CASE WHEN 条件 THEN 表达式 ELSE NULL END", 140);
          }
          for (const auto *name : {"IFNULL", "NULLIF", "COALESCE", "CAST", "UPPER", "SUBSTRING",
                                   "CONCAT", "REPLACE", "ROUND", "CHAR_LENGTH", "LENGTH"})
            call(name, name, "函数索引表达式", CompletionKind::Function, 120);
        }
        for (const auto *name : {"JSON_DEPTH", "JSON_LENGTH"})
          call(name, name, "expression index function", CompletionKind::Function, 120);
        if (dialect != Dialect::TiDB)
          for (const auto *name : {"ABS", "LOWER", "TRIM"})
            call(name, name, "expression index function", CompletionKind::Function, 120);
      }
      return;
    }
    if (isDorisGrammar(options.language.extension) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      call("CAST", "CAST", "CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
      if (!detail::dorisBefore4(options.language))
        call("TRY_CAST", "TRY_CAST", "TRY_CAST(表达式 AS 目标类型)", CompletionKind::Function, 85);
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      call("CONVERT", "CONVERT", "CONVERT(expr, type) / CONVERT(expr USING charset)", CompletionKind::Function, 85);
    if (site == Invocation::Expression && qualifier.empty() && !quotedPrefix && !parameterPrefix &&
        nameSite.mySqlFullText != MySqlFullTextCompletion::Term &&
        hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlFullTextSearch)) {
      add("MATCH", opened ? "MATCH" : "MATCH() AGAINST ('')", "full-text relevance",
          CompletionKind::Function, 85, opened ? 5 : 6);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(17) && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      for (const auto *name : {"JSON_EXISTS", "JSON_VALUE", "JSON_QUERY"})
        call(name, name, "PostgreSQL SQL/JSON", CompletionKind::Function, 85);
    if (dialect == Dialect::Oracle && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto *name : {"JSON_VALUE", "JSON_QUERY"})
        call(name, name, "Oracle SQL/JSON", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::ClickHouse && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const auto &function : clickHouseArrayFunctions)
        call(function.name, function.name, "ClickHouse higher-order array function", CompletionKind::Function, 85);
      for (const auto *function : {"map", "mapKeys", "mapValues", "mapFromArrays", "MAP_FROM_ARRAYS"})
        call(function, function, "ClickHouse Map", CompletionKind::Function, 85);
      for (const auto *function : {"array", "arrayElement", "arrayElementOrNull"})
        call(function, function, "ClickHouse Array", CompletionKind::Function, 85);
      for (const auto *function : {"tuple", "tupleElement"})
        call(function, function, "ClickHouse Tuple", CompletionKind::Function, 85);
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix) {
      for (const std::string function : {"list_transform", "list_filter", "list_reduce"}) {
        const std::string placeholder = function == "list_reduce" ? "lambda acc, x: " : "lambda x: ";
        const auto snippet = function + "(list, " + placeholder + ")";
        add(function, opened ? function : snippet, "DuckDB higher-order list function", CompletionKind::Function,
            85, function.size() + (opened ? 0 : 1), opened ? 0 : 4);
      }
    }
    if (options.language.extension == SqlExtension::DuckDb && site == Invocation::Expression &&
        qualifier.empty() && !quotedPrefix)
      call("COLUMNS", "COLUMNS", "DuckDB column selection", CompletionKind::Function, 85);
    if (options.language.extension == SqlExtension::StarRocks && site == Invocation::Expression &&
        !before.empty() && wordAt(before, before.size() - 1, "QUALIFY") &&
        qualifier.empty() && !quotedPrefix) {
      for (const auto *name : {"ROW_NUMBER", "RANK", "DENSE_RANK"}) {
        const std::string insertion = opened ? name : std::string(name) + "()";
        add(name, insertion, "StarRocks ranking function", CompletionKind::Function, 155, insertion.size());
      }
    }
    const auto pgOwners = qualifier.empty() ? names.postgresRoutinePath() : std::vector<std::string>{};
    const auto routinePrefix = [&](const std::string &database, const std::string &schema,
                                   const std::string &package) -> std::optional<std::vector<std::string>> {
      if (package.empty()) {
        if (!catalogQualifierMatches(database, schema)) return {};
        const bool qualify = qualifier.empty() && !schema.empty() &&
            ((dialect == Dialect::SQLServer && !procedure) || dialect == Dialect::Db2 ||
             key(schema) != key(names.schema)) &&
            !mysqlDatabaseQualifier();
        return qualify ? std::vector<std::string>{schema} : std::vector<std::string>{};
      }
      if (dialect == Dialect::Firebird && database == names.database) {
        if (qualifier.empty()) return std::vector<std::string>{package};
        if (qualifier.size() == 1 && key(qualifier.front()) == key(package)) return std::vector<std::string>{};
        return {};
      }
      if (dialect != Dialect::Oracle || database != names.database) return {};
      if (qualifier.empty()) {
        if (!schema.empty() && key(schema) != key(names.schema)) return std::vector<std::string>{schema, package};
        return std::vector<std::string>{package};
      }
      if (qualifier.size() == 1) {
        if (key(qualifier.front()) == key(schema)) return std::vector<std::string>{package};
        if (key(qualifier.front()) == key(package) &&
            (names.schema.empty() || key(schema) == key(names.schema))) return std::vector<std::string>{};
      } else if (qualifier.size() == 2 && key(qualifier[0]) == key(schema) &&
                 key(qualifier[1]) == key(package)) {
        return std::vector<std::string>{};
      }
      return {};
    };
    const bool indexExpression = indexExpressionList ||
        (cursorQuery && cursorQuery->kind == StatementKind::Create &&
         cursorQuery->ddl && cursorQuery->ddl->object == ObjectKind::Index &&
         dialect == Dialect::PostgreSQL);
    const auto emit = [&](const RoutineDefinition &r, std::string_view category) {
      if (postgresPageExpression && r.kind != RoutineKind::Scalar && r.kind != RoutineKind::Unknown) return;
      if (site == Invocation::Expression && options.language.extension == SqlExtension::Dameng &&
          (!routineQueryContext || routineQueryContext->environment == SemanticEnvironment::Sql) &&
          damengOutputSignature(r)) return;
      if (site == Invocation::ExecuteScalar && options.language.extension == SqlExtension::Dameng &&
          !damengModuleFunction(r)) return;
      if (r.procedure != procedure || trigger != (r.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (r.kind == RoutineKind::EventTriggerFunction)) return;
      if (tableValued && dialect == Dialect::Firebird && r.kind != RoutineKind::TableFunction) return;
      if (r.proceduralScope) {
        const bool scoped = qualifier.size() == 1 && r.proceduralLabel == qualifier.front();
        if (r.oracleRecordType && !options.language.oracleAtLeast(18)) return;
        if (scoped || (qualifier.empty() && r.proceduralUnqualified))
          call(r.name, spelling(r.name, quotedPrefix), r.oracleRecordType
                   ? "PL/SQL record constructor" : "local PL/SQL subprogram",
               r.procedure ? CompletionKind::Procedure : CompletionKind::Function, 152);
        return;
      }
      if (indexExpression &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window ||
           r.kind == RoutineKind::TableFunction || r.volatility == FunctionVolatility::Stable ||
           r.volatility == FunctionVolatility::Volatile)) return;
      if (dialect == Dialect::SQLServer && !procedure &&
          (r.kind == RoutineKind::TableFunction) != tableValued) return;
      if (dialect == Dialect::Oracle && !procedure) {
        if (r.oracleSqlMacro) {
          if (featureStatus(dialect, options.language, oracleMacroFeature(*r.oracleSqlMacro)) != FeatureStatus::Available)
            return;
          const bool procedural = routineQueryContext &&
              routineQueryContext->environment != SemanticEnvironment::Sql;
          if (!procedural && (*r.oracleSqlMacro == OracleSqlMacroKind::Table) != tableValued)
            return;
        } else if (tableValued && r.kind != RoutineKind::TableFunction) {
          return;
        }
      }
      if (site == Invocation::ExecuteScalar && r.kind != RoutineKind::Scalar &&
          r.kind != RoutineKind::Unknown) return;
      if (tableValued && dialect == Dialect::PostgreSQL &&
          (r.kind == RoutineKind::Aggregate || r.kind == RoutineKind::Window)) return;
      if (!procedure && dialect == Dialect::PostgreSQL && r.schema == "pg_catalog") {
        const auto name = fold(r.name);
        if (name == "MODE" || name == "PERCENTILE_DISC" || name == "PERCENTILE_CONT") return;
      }
      const auto scope = routinePrefix(r.database, r.schema, r.packageName);
      if (!scope) return;
      std::string label, insertion;
      for (const auto &part : *scope) {
        label += part + ".";
        insertion += spelling(part) + ".";
      }
      if (!r.packageName.empty() && !scope->empty())
        add(label.substr(0, label.size() - 1), insertion, dialect == Dialect::Firebird ? "Firebird package" : "Oracle package",
            CompletionKind::Package, 115);
      const bool onDb2Path = dialect == Dialect::Db2 && names.db2RoutinePath &&
          db2PathContains(*names.db2RoutinePath, r.schema);
      int priority = onDb2Path ? 125 : 110;
      if (dialect == Dialect::PostgreSQL && qualifier.empty() && !r.schema.empty()) {
        if (r.schema == names.schema) priority = 119;
        else if (r.schema != "pg_catalog" && std::find(pgOwners.begin(), pgOwners.end(), r.schema) != pgOwners.end())
          priority = 115;
      }
      const auto name = insertion + spelling(r.name, quotedPrefix);
      const auto detail = std::to_string(r.minArguments) + ".." + (r.variadic ? "*" : std::to_string(r.maxArguments)) +
          " args" + std::string(category) + (onDb2Path ? " · SQL path" : "");
      if (sqlServerSchemaGap()) {
        // A dotted routine reference needs an explicit owner. Do not
        // borrow the active database's schema or swallow comments.
        auto replacement = result.replacement;
        if (!includeSchemaGap(replacement)) return;
        const auto qualified = spelling(r.schema, true) + "." + name;
        const bool appendParens = !bareCall && !opened;
        add(r.schema + "." + r.name, qualified + (appendParens ? "()" : ""), detail,
            procedure ? CompletionKind::Procedure : CompletionKind::Function,
            110, qualified.size() + (appendParens ? 1 : 0), 0, replacement, r.name, r.comment);
      } else if (dialect == Dialect::Firebird && procedure && r.minArguments == 0)
        add(label + r.name, name, detail, CompletionKind::Procedure, 110,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, {}, r.comment);
      else
        call(label + r.name, name, detail, procedure ? CompletionKind::Procedure : CompletionKind::Function,
             priority, r.comment);
    };
    const bool handlerRead = nameSite.mysqlHandlerExpression ||
        (cursorQuery && cursorQuery->mysqlHandler &&
            cursorQuery->mysqlHandler->action == MySqlHandlerAction::Read);
    const bool eventSchedule = routine.ast.mysqlEvent &&
        std::any_of(routine.ast.nodes.begin(), routine.ast.nodes.end(), [&](const auto &node) {
          return node.kind == ProceduralKind::EventScheduleExpression &&
                 node.expression.begin <= result.replacement.begin &&
                 result.replacement.begin < node.expression.end;
        });
    const bool oracleProceduralCall = dialect == Dialect::Oracle && routineHeader &&
        (routineSite.oracleProcedureName || routineSite.oracleScalarInitializer ||
         (routineQueryContext && routineQueryContext->environment != SemanticEnvironment::Sql));
    const bool standardQualifier = (qualifier.size() == 1 && qualifier.front() == "STANDARD") ||
        (qualifier.size() == 2 && qualifier.front() == "SYS" && qualifier.back() == "STANDARD");
    if (oracleProceduralCall && options.language.extension == SqlExtension::None &&
        site == Invocation::Expression && !parameterPrefix && !quotedPrefix && (qualifier.empty() || standardQualifier)) {
      for (const std::string builtin : {"SQLCODE", "SQLERRM"}) {
        const auto shadowed = qualifier.empty() && routineQueryContext &&
            (std::any_of(routineQueryContext->localSymbols().begin(), routineQueryContext->localSymbols().end(),
                         [&](const auto &symbol) { return symbol.name.size() == 1 && symbol.name.front() == builtin; }) ||
             std::any_of(routineQueryContext->routines.begin(), routineQueryContext->routines.end(),
                         [&](const auto &routine) {
                           return routine.proceduralScope && routine.proceduralUnqualified && routine.name == builtin;
                         }));
        if (shadowed) continue;
        if (builtin == "SQLCODE")
          add(builtin, builtin, "current PL/SQL error code", CompletionKind::Function, 140);
        else
          call(builtin, builtin, "message for a PL/SQL error code", CompletionKind::Function, 140);
      }
    }
    if (!eventSchedule && !handlerRead && routineQueryContext)
      for (const auto &r : routineQueryContext->routines)
        if (!r.name.empty() && (!r.proceduralScope || oracleProceduralCall)) emit(r, " · current routine");
    if (oracleProceduralCall && !routineQueryContext)
      forEachOracleLocalCallable(routine.ast, visibleRoutineScope(), cursor,
          [&](auto kind, auto id, bool unqualified) {
        stop();
        auto signature = kind == OracleLocalCallable::Subprogram
            ? oracleLocalSignature(routine.ast, routine.ast.oracleSubprograms[id])
            : kind == OracleLocalCallable::RecordConstructor ? oracleRecordSignature(routine.ast, id)
                                                             : oracleCollectionSignature(routine.ast, id);
        signature.proceduralUnqualified = unqualified;
        emit(signature, {});
      });
    // Local PL/SQL names above remain visible even if the catalog has no
    // matching owner. Avoid scanning every overload for WHERE alias.<caret>.
    if (!eventSchedule && !handlerRead && catalog && !skipOracleMemberScan()) {
      const auto wanted=fold(prefix);
      const auto matches = [&](const std::string &database, const std::string &schema,
                               const std::string &package, const std::string &routine, bool fuzzy) -> std::optional<int> {
        stop();
        const auto scope = routinePrefix(database, schema, package);
        if (!scope) return {};
        // Existing exact lookups include schema in the non-package display name.
        if (package.empty()) return nameMatch(catalogLabel(schema, routine), wanted, fuzzy);
        std::string label;
        for (const auto &part : *scope) label += part + ".";
        if (const auto direct = nameMatch(label + routine, wanted, fuzzy)) return direct;
        if (!scope->empty()) return nameMatch(label.substr(0, label.size() - 1), wanted, fuzzy);
        return {};
      };
      const auto lookup = qualifiedCatalogContext();
      auto listing = prefix.empty() && qualifier.empty()
          ? catalog->listRoutines(lookup, procedure, options.maxCatalogEntries + 1)
          : catalog->matchingRoutines(lookup, procedure, options.maxCatalogEntries + 1,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return matches(database, schema, package, routine, true).has_value();
              });
      if (listing.size() > options.maxCatalogEntries) {
        listing.resize(options.maxCatalogEntries);
        result.truncated = true;
        if (!wanted.empty()) {
          DirectMatchBudget budget{options.maxItems, options.maxItems};
          auto direct = catalog->matchingRoutines(lookup, procedure, 2 * options.maxItems,
              [&](const auto &database, const auto &schema, const auto &package, const auto &routine) {
                return budget.accept(matches(database, schema, package, routine, false));
              });
          listing.insert(listing.end(), std::make_move_iterator(direct.begin()),
                                        std::make_move_iterator(direct.end()));
        }
      }
      for (const auto &r : listing) emit(r, catalog->current() ? "" : " · cached");
    }
    if (tableValued) {
      if (dialect == Dialect::PostgreSQL && !procedure &&
          (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog")))
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          if (!builtin.nativeTableResult) continue;
          const auto name = spelling(canonicalIdentifier(dialect, builtin.name, false), quotedPrefix);
          call(builtin.name, name, "native function returning named fields", CompletionKind::Function, 120);
        }
      if (dialect == Dialect::Oracle && qualifier.empty() && !quotedPrefix)
        call("TABLE", "TABLE", "Oracle collection row source", CompletionKind::Function, 120);
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
          options.language.postgresAtLeast(17) && qualifier.empty() && !quotedPrefix)
        call("JSON_TABLE", "JSON_TABLE", "PostgreSQL SQL/JSON row source", CompletionKind::Function, 120);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !quotedPrefix)
        for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit,
                                SqlServerRowFunction::GenerateSeries, SqlServerRowFunction::ContainsTable,
                                SqlServerRowFunction::FreeTextTable}) {
          if (sqlServerRowFunctionStatus(kind, options.language) != FeatureStatus::Available) continue;
          const std::string name(sqlServerRowFunctionName(kind));
          call(name, name, "SQL Server table-valued function", CompletionKind::Function, 115);
        }
      return;
    }
    const bool nativeScope=dialect==Dialect::PostgreSQL && qualifier.size()==1 && qualifier.front()=="pg_catalog";
    if (procedure || site == Invocation::ExecuteScalar || (!qualifier.empty() && !nativeScope)) return;
    const bool db2Olap = dialect == Dialect::Db2 && site == Invocation::Expression &&
                         !quotedPrefix && !parameterPrefix && db2OlapSite();
    const bool historicalTransaction = cockroachTransactionTimestampSite();
    for (const auto &builtin:builtinOperators({dialect, options.language.extension})) {
      if (isDorisGrammar(builtin.nativeProfile) && detail::dorisCollectionFunction(builtin.name) &&
          (!qualifier.empty() || quotedPrefix ||
           (builtin.name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))))
        continue;
      if (historicalTransaction && (builtin.name == "WITH_MIN_TIMESTAMP" || builtin.name == "WITH_MAX_STALENESS"))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14))
        continue;
      if (dialect == Dialect::PostgreSQL && builtin.name == "RANDOM_NORMAL" &&
          (!usesCoreSqlGrammar(options.language.extension) || !options.language.postgresAtLeast(16))) continue;
      if (dialect == Dialect::SQLServer) {
        if (extremumName(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(16))) continue;
        if (const auto *jsonScalar = sqlServerJsonScalar(builtin.name);
            jsonScalar && (quotedPrefix || featureStatus(dialect, options.language, jsonScalar->feature) != FeatureStatus::Available))
          continue;
        if (sqlServerConstructor(builtin.name) && (quotedPrefix || !options.language.sqlServerAtLeast(11)))
          continue;
        if (const auto *fn = sqlServerDateFunction(builtin.name);
            fn && (quotedPrefix || !options.language.sqlServerAtLeast(fn->since))) continue;
        if (builtin.name == "ISNULL" && quotedPrefix) continue;
        if ((builtin.name == "IIF" || builtin.name == "CHOOSE") && (quotedPrefix || options.language.extension != SqlExtension::None ||
            !options.language.sqlServerAtLeast(11))) continue;
        if (builtin.name == "STRING_AGG" && (quotedPrefix ||
            featureStatus(dialect, options.language, SqlFeature::SqlServerStringAgg) != FeatureStatus::Available))
          continue;
        const auto json = sqlServerJsonSyntax(builtin.name);
        if (json && featureStatus(dialect, options.language, json->feature) != FeatureStatus::Available)
          continue;
        if ((sqlServerApproxPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)) ||
            (sqlServerExactPercentile(builtin.name) && (quotedPrefix ||
             featureStatus(dialect, options.language, SqlFeature::SqlServerExactPercentiles) != FeatureStatus::Available)))
          continue;
      }
      if (mySqlJsonAggregate({dialect, options.language.extension}, builtin.name) &&
          (quotedPrefix || !mySqlJsonAggregateAvailable(dialect, options.language))) continue;
      if (const auto *fn = mySqlJsonFunction({dialect, options.language.extension}, builtin.name);
          fn && (quotedPrefix || !fn->available(dialect, options.language))) continue;
      if (dialect == Dialect::MySQL && builtin.name == "JSON_VALUE" && !options.language.mySqlAtLeast(8, 0, 21))
        continue;
      if (dialect == Dialect::SQLServer && (builtin.name == "CONTAINS" || builtin.name == "FREETEXT")) {
        auto i = before.size();
        while (i && isSymbol(before[i - 1], "(")) --i;
        const bool condition = i && (wordAt(before, i - 1, "WHERE") || wordAt(before, i - 1, "HAVING") ||
            wordAt(before, i - 1, "ON") || wordAt(before, i - 1, "WHEN") ||
            wordAt(before, i - 1, "AND") || wordAt(before, i - 1, "OR") || wordAt(before, i - 1, "NOT"));
        if (condition && site == Invocation::Expression && qualifier.empty() && !quotedPrefix)
          call(builtin.name, builtin.name, "SQL Server full-text predicate", CompletionKind::Function, 85);
        continue;
      }
      if ((handlerRead || postgresPageExpression) && builtin.kind != RoutineKind::Scalar) continue;
      if (trigger != (builtin.kind == RoutineKind::TriggerFunction) ||
          eventTrigger != (builtin.kind == RoutineKind::EventTriggerFunction)) continue;
      if (indexExpression &&
          (builtin.kind != RoutineKind::Scalar || builtin.volatility == FunctionVolatility::Stable ||
           builtin.volatility == FunctionVolatility::Volatile)) continue;
      // Catalog routines and ordered-set names use identifier spelling.
      // Plain built-in templates would discard an explicit identifier quote.
      if (quotedPrefix && !builtin.requiresWithinGroup) continue;
      if (dialect == Dialect::Db2 && builtin.kind == RoutineKind::Window) {
        if (!db2Olap) continue;
        if (opened || !options.snippets) {
          call(builtin.name, builtin.name, "Db2 OLAP", CompletionKind::Function, 35);
        } else {
          const bool ordered = db2WindowRequiresOrder(builtin.name);
          const auto insertion = builtin.name + (builtin.minArguments == 2 ? "(, 1)" : "()") +
                                 (ordered ? " OVER (ORDER BY )" : " OVER ()");
          add(builtin.name, insertion, "Db2 OLAP", CompletionKind::Function, 35,
              builtin.minArguments ? builtin.name.size() + 1 : insertion.size() - 1);
        }
        continue;
      }
      if (builtin.requiresWithinGroup) {
        const auto name=spelling(canonicalIdentifier(dialect,builtin.name,false),quotedPrefix);
        const bool mode=builtin.name=="MODE";
        const auto lead=name+(mode?"(":"(0.5")+") WITHIN GROUP (ORDER BY ";
        const bool analytic = dialect == Dialect::SQLServer && sqlServerExactPercentile(builtin.name);
        add(builtin.name,opened ? name : lead + (analytic ? ") OVER ()" : ")"),
            analytic ? "SQL Server analytic percentile" :
            dialect == Dialect::SQLServer ? "SQL Server approximate percentile" : "PostgreSQL ordered-set aggregate",
            CompletionKind::Function,75,opened?name.size():mode?lead.size():name.size()+1,
            !opened && !mode?3:0);
      } else if (qualifier.empty() || builtin.nativeProfile != SqlExtension::None ||
                 (nativeScope && options.language.extension == SqlExtension::None &&
                  postgresCalendarFunction(builtin.name))) {
        static const std::set<std::string> valueKeywords{
            "CURRENT_DATE","CURRENT_TIME","CURRENT_TIMESTAMP","CURRENT_USER","SESSION_USER","SYSTEM_USER",
            "CURRENT_CATALOG","CURRENT_ROLE","CURRENT_SCHEMA","USER","LOCALTIME","LOCALTIMESTAMP","SYSDATE","SYSTIMESTAMP",
            "SESSIONTIMEZONE","DBTIMEZONE"};
        const bool bare=valueKeywords.count(builtin.name) &&
            (!mysql(dialect) || builtin.name!="SYSDATE");
        if (dialect == Dialect::SQLServer &&
            (builtin.name == "CONVERT" || builtin.name == "TRY_CONVERT" || builtin.name == "TRY_CAST")) {
          const auto args = builtin.name == "TRY_CAST" ? "(expression AS data_type)" :
                                                       "(data_type, expression [, style])";
          call(builtin.name, builtin.name, builtin.name + args, CompletionKind::Function, 15);
        } else if (bare)
          add(builtin.name,builtin.name,"SQL value keyword",CompletionKind::Function,15);
        else {
          const auto profile = builtin.nativeProfile == SqlExtension::None ? dialectName(dialect) :
              dialectProfileName({dialect, builtin.nativeProfile});
          call(builtin.name, builtin.name, "built-in · " + std::string(profile) + " · " + routineKindName(builtin.kind),
               CompletionKind::Function, 15);
        }
      }
    }
  }

void Completer::grammarKeyword(const std::string &word, const char *detail, int priority) {
    // Transform grammar words at their source. Some catalog names and
    // context-sensitive values also use the Keyword icon and must stay exact.
    auto insert = word;
    const bool phrase = std::all_of(word.begin(), word.end(), [](char ch) {
      return (ch >= 'A' && ch <= 'Z') || ch == ' ' || ch == '_';
    });
    if (phrase && options.keywordCase != KeywordCase::Upper) {
      const bool preserve = options.keywordCase == KeywordCase::Preserve;
      const bool typed = preserve && !prefix.empty() && word.rfind(fold(prefix), 0) == 0;
      if (!preserve || (typed && prefix != fold(prefix)))
        for (auto &ch : insert)
          if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
      if (typed) insert.replace(0, prefix.size(), prefix);
    }
    add(word, insert, detail, CompletionKind::Keyword, priority);
  }

void Completer::keywords() {
    if (sqlServerOutput || (expect == Expect::Relation && nameSite.kind == NameCompletionKind::LockRelation))
      return;
    if (expect == Expect::CursorName || expect == Expect::ScalarVariable ||
        expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn)
      return;
    if (expect == Expect::VariableTarget) {
      for (const auto &word:keywordChoices)
        grammarKeyword(word, "clause keyword", 150);
      if (dialect == Dialect::PostgreSQL && !before.empty() && fold(before.back().value) == "INTO")
        add("STRICT", "STRICT", "exactly one result row", CompletionKind::Keyword, 110);
      return;
    }
    if (expect == Expect::PredicateOperator) {
      for (const auto &choice : predicateOperatorChoices) {
        std::string insert = choice.insertText;
        if (choice.isKeywordPhrase && options.keywordCase != KeywordCase::Upper) {
          const bool preserve = options.keywordCase == KeywordCase::Preserve;
          const bool typed = preserve && !prefix.empty() && choice.label.rfind(fold(prefix), 0) == 0;
          if (!preserve || (typed && prefix != fold(prefix))) {
            for (std::size_t i = 0; i < insert.size() && ((insert[i] >= 'A' && insert[i] <= 'Z') || insert[i] == ' '); ++i)
              if (insert[i] >= 'A' && insert[i] <= 'Z') insert[i] += 'a' - 'A';
          }
          if (typed) {
            const auto n = std::min(prefix.size(), insert.size());
            insert.replace(0, n, prefix.substr(0, n));
          }
        }
        add(choice.label, insert, choice.detail, choice.kind, choice.priority, choice.cursor);
      }
      return;
    }
    if(expect==Expect::FixedKeywords || expect==Expect::SelectContinuation) {
      int priority=150;
      for(const auto &word:keywordChoices) {
        grammarKeyword(word, "clause keyword", priority);
        if(expect==Expect::SelectContinuation) --priority;
      }
      return;
    }
    if (expect==Expect::InspectionKeyword) {
      for (const auto &word : inspectionWords) grammarKeyword(word, "inspection keyword", 130);
      return;
    }
    if(expect==Expect::ExecuteModule || expect==Expect::TriggerFunction || expect==Expect::CatalogObject || expect==Expect::ObjectDeclaration || expect==Expect::WriteColumn || expect==Expect::ReferenceColumn || expect==Expect::ColumnList || expect==Expect::JoinColumn || expect==Expect::OutputColumn)return;
    if (!qualifier.empty() || parameterPrefix || quotedPrefix)
      return;
    const auto &version = options.language.nativeProductVersion;
    if (dialect == Dialect::HsqlDb && expect == Expect::Expression && (!version || version->couldMeet(2, 5)))
      add("PERIOD", "PERIOD", "HyperSQL period predicate", CompletionKind::Keyword, 85);
    std::vector<std::string> words = {
        "SELECT",      "FROM",       "WHERE",      "JOIN",        "LEFT JOIN",
        "RIGHT JOIN",  "INNER JOIN", "CROSS JOIN", "ON",          "AS",
        "GROUP BY",    "HAVING",     "ORDER BY",   "ASC",         "DESC",
        "AND",         "OR",         "NOT",        "NULL",        "IS NULL",
        "IS NOT NULL", "IN",         "EXISTS",     "BETWEEN",     "LIKE",
        "DISTINCT",    "UNION",      "UNION ALL",  "WITH",        "CASE",
        "WHEN",        "THEN",       "ELSE",       "END",         "INSERT INTO",
        "VALUES",      "UPDATE",     "SET",        "DELETE FROM", "CREATE",
        "ALTER",       "DROP",       "TABLE",      "VIEW",        "INDEX",
        "FUNCTION",    "PROCEDURE",  "TRIGGER",    "PRIMARY KEY", "FOREIGN KEY",
        "REFERENCES",  "CHECK",      "UNIQUE",     "NOT NULL",    "DEFAULT",
        "BEGIN",       "RETURN",     "DECLARE",    "IF",          "WHILE",
        "COMMIT",      "ROLLBACK"};
    if (expect == Expect::Expression)
      words.erase(std::remove(words.begin(), words.end(), "WITH"), words.end());
    if (expect == Expect::Expression) {
      if (const auto expected = expectedComparisonType();
          expected && (expected->category == ValueType::Boolean || expected->family == TypeFamily::Boolean)) {
        grammarKeyword("TRUE", "boolean literal", 155);
        grammarKeyword("FALSE", "boolean literal", 155);
      }
    }
    if (routineSite.mysqlAssignmentDefault == RoutineCompletionSite::AssignmentDefault::Unavailable)
      words.erase(std::remove(words.begin(), words.end(), "DEFAULT"), words.end());
    if (cursorQuery && cursorQuery->kind == StatementKind::Select && !prefix.empty()) {
      const auto oracleModern = featureStatus(dialect, options.language, SqlFeature::OracleModernSetOperators);
      const bool mysqlSupportsSet =
          featureStatus(dialect, options.language, SqlFeature::MySqlIntersectExcept) != FeatureStatus::RequiresNewerVersion;
      if (mysqlSupportsSet) {
        words.emplace_back("INTERSECT");
        if (dialect != Dialect::Oracle || oracleModern == FeatureStatus::Available) words.emplace_back("EXCEPT");
      }
      if (dialect == Dialect::Oracle || dialect == Dialect::OceanBase || dialect == Dialect::H2)
        words.emplace_back("MINUS");
    }
    if (mysql(dialect) || dialect == Dialect::PostgreSQL ||
        dialect == Dialect::SQLite || dialect == Dialect::H2) {
      words.push_back("LIMIT");
      words.push_back("OFFSET");
    }
    if (dialect == Dialect::PostgreSQL)
      for (auto w : {"RETURNING", "ON CONFLICT", "MATERIALIZED VIEW", "LATERAL",
                     "ILIKE", "NOT ILIKE", "IS DISTINCT FROM",
                     "IS NOT DISTINCT FROM", "LANGUAGE plpgsql", "ELSIF"})
        words.push_back(w);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
      words.insert(words.end(), {"SIMILAR TO", "NOT SIMILAR TO"});
    if (mysql(dialect) && options.language.extension == SqlExtension::None && expect == Expect::Expression &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix && !prefix.empty() && prefix.front() == '_') {
      const auto next = nextCompletionToken();
      const bool literalFollows = next != tokens.end() &&
          (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
      for (const auto charset : mySqlLiteralCharsets) {
        const std::string introducer = "_" + std::string(charset);
        add(introducer, literalFollows ? introducer : introducer + "''", "character-set introducer", CompletionKind::Keyword,
            130, introducer.size() + (literalFollows ? 0 : 1));
      }
    }
    if (dialect==Dialect::PostgreSQL && expect==Expect::Expression)
      add("ARRAY","ARRAY[","array constructor",CompletionKind::Keyword,95);
    if ((dialect == Dialect::MySQL || dialect == Dialect::MariaDB) && !routineHeader &&
        expect == Expect::Statement) {
      add("LOCK TABLES", "LOCK TABLES ", "acquire session table locks", CompletionKind::Keyword, 125);
      add("UNLOCK TABLES", "UNLOCK TABLES;", "release session table locks", CompletionKind::Keyword, 125);
      add("HANDLER", "HANDLER ", "open, read or close a table handler in this session", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::PostgreSQL && routineHeader && expect == Expect::Statement) {
      add("FOREACH", "FOREACH ", "iterate over an array in PL/pgSQL", CompletionKind::Keyword, 125);
      if (routineSite.statement && !routine.ast.edbSpl &&
          routine.ast.postgresBody == PostgresRoutineBody::PlPgSql)
        grammarKeyword("EXECUTE", "run a dynamic SQL command", 135);
      if (routineSite.gaussExceptionSection)
        grammarKeyword("EXCEPTION", "start exception handlers", 145);
      if (routineSite.gaussRethrow) {
        const bool terminator = completionSymbolFollows(';');
        add("RAISE", terminator ? "RAISE" : "RAISE;", "rethrow the active exception", CompletionKind::Keyword, 151);
      } else {
        add("RAISE", "RAISE ", "report a message or error in PL/pgSQL", CompletionKind::Keyword, 125);
      }
      add("ASSERT", "ASSERT ", "check a PL/pgSQL condition", CompletionKind::Keyword, 125);
    }
    if (dialect == Dialect::Oracle)
      for (auto w :
           {"DUAL", "CONNECT BY", "START WITH", "ROWNUM", "ROWID",
            "ELSIF", "EXCEPTION", "LOOP", "AUTHID CURRENT_USER"})
        words.push_back(w);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None &&
        routineHeader && expect == Expect::Statement)
      add("FORALL", "FORALL ", "bulk PL/SQL statement", CompletionKind::Keyword, 130);
    if ((dialect == Dialect::Oracle || dialect == Dialect::Exasol) && expect == Expect::Expression) {
      const auto trailing = [&](std::size_t offset, std::string_view word) {
        return before.size() > offset && before[before.size() - offset - 1].kind == TokenKind::Word &&
               fold(before[before.size() - offset - 1].value) == word;
      };
      const bool connectStart = trailing(0, "BY") && trailing(1, "CONNECT");
      if (connectStart) words.insert(words.end(), {"NOCYCLE", "PRIOR", "LEVEL"});
      if (trailing(0, "NOCYCLE") && trailing(1, "BY") && trailing(2, "CONNECT"))
        words.insert(words.end(), {"PRIOR", "LEVEL"});
      if (cursorQuery && cursorQuery->hierarchy && cursorQuery->hierarchy->connectBy) {
        const auto &tree = *cursorQuery->hierarchy;
        const auto inside = [&](SourceRange range) {
          return range.end && result.replacement.begin >= range.begin && result.replacement.begin < range.end;
        };
        words.push_back("LEVEL");
        if (!inside(tree.startWithRange)) words.push_back("PRIOR");
        if (!inside(tree.startWithRange) && !inside(tree.connectByRange)) {
          words.push_back("CONNECT_BY_ROOT");
          words.push_back("CONNECT_BY_ISLEAF");
          if (tree.noCycle) words.push_back("CONNECT_BY_ISCYCLE");
        }
      }
    }
    if (dialect == Dialect::H2) {
      words.insert(words.end(), {"FETCH FIRST", "ILIKE"});
      const auto mode = options.language.extension;
      if (h2MySqlFamilyMode(mode)) {
        words.emplace_back("REPLACE INTO");
        words.emplace_back("INSERT IGNORE INTO");
      }
      if (supportsH2ModeFeature(mode, H2ModeFeature::SelectTop)) words.emplace_back("TOP");
      if (supportsH2ModeFeature(mode, H2ModeFeature::Minus)) words.emplace_back("MINUS");
    }
    if (dialect == Dialect::SQLServer)
      for (auto w : {"TOP", "OUTPUT", "GO", "MERGE", "CROSS APPLY",
                     "OUTER APPLY", "TRY", "CATCH", "EXEC"})
        words.push_back(w);
    if (mysql(dialect))
      for (auto w : {"AUTO_INCREMENT", "ENGINE", "DELIMITER", "ELSEIF", "LEAVE",
                     "LOOP", "CALL"})
        words.push_back(w);
    if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)
      for(auto w:{"GROUPING SETS","ROLLUP","CUBE"})words.push_back(w);
    if(mysql(dialect))words.push_back("WITH ROLLUP");
    if (expect == Expect::Statement) {
      words={"SELECT","INSERT INTO","UPDATE","DELETE FROM","CREATE","ALTER","DROP",
             "WITH","BEGIN","COMMIT","ROLLBACK","TRUNCATE","SET"};
      if (!routineHeader && names.olapCatalogs) {
        words.push_back("USE");
        words.push_back(options.language.extension == SqlExtension::StarRocks ? "SET CATALOG" : "SWITCH");
      }
      if (dialect == Dialect::Oracle)
        words.insert(words.end(), {"SAVEPOINT", "ROLLBACK TO", "SET TRANSACTION"});
      if (dialect == Dialect::Informix) {
        words.insert(words.end(), {"DATABASE", "CLOSE DATABASE", "BEGIN WORK"});
        if (names.informixDatabaseScope == InformixDatabaseScope::Closed)
          words = {"DATABASE", "CREATE DATABASE", "DROP DATABASE"};
      }
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"VALUES", "SET SCHEMA", "SET PATH", "SET CURRENT ISOLATION",
                                  "LOCK TABLE", "SET CURRENT LOCK TIMEOUT", "EXPLAIN", "MERGE INTO"});
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle || dialect == Dialect::SQLServer ||
          dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(), {"GRANT", "REVOKE"});
      if (dialect == Dialect::Trino) {
        words = {"SELECT", "WITH", "VALUES", "TABLE", "INSERT INTO", "DELETE FROM", "CREATE TABLE", "CREATE VIEW",
                 "ALTER TABLE", "DROP", "EXPLAIN", "SHOW", "DESCRIBE", "USE", "SET SESSION", "RESET SESSION", "SET PATH", "SET ROLE",
                 "PREPARE", "EXECUTE", "DEALLOCATE PREPARE", "CREATE MATERIALIZED VIEW",
                 "REFRESH MATERIALIZED VIEW", "DROP MATERIALIZED VIEW"};
        if (options.language.extension != SqlExtension::PrestoSql) words.insert(words.end(), {"UPDATE", "MERGE INTO"});
        if (featureStatus(dialect, options.language, SqlFeature::TrinoRenameMaterializedView) == FeatureStatus::Available)
          words.push_back("ALTER MATERIALIZED VIEW");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoExecuteImmediate) == FeatureStatus::Available)
          words.push_back("EXECUTE IMMEDIATE");
        if (featureStatus(dialect, options.language, SqlFeature::TrinoSetTimeZone) == FeatureStatus::Available)
          words.push_back("SET TIME ZONE");
      }
      if (dialect == Dialect::Firebird) {
        words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                 "CREATE TABLE", "CREATE VIEW", "CREATE INDEX", "CREATE SEQUENCE", "ALTER TABLE",
                 "DROP", "COMMIT", "ROLLBACK", "CREATE FUNCTION", "CREATE PROCEDURE", "EXECUTE BLOCK", "EXECUTE PROCEDURE",
                 "CREATE TRIGGER", "ALTER TRIGGER", "DROP TRIGGER"};
        if (routineHeader) {
          words = {"SELECT", "WITH", "INSERT INTO", "UPDATE", "UPDATE OR INSERT INTO", "DELETE FROM",
                   "MERGE INTO", "BEGIN", "EXIT", "FOR SELECT", "FOR WITH", "WHILE", "IF", "OPEN", "FETCH", "CLOSE",
                   "EXCEPTION", "WHEN", "IN AUTONOMOUS TRANSACTION DO", "EXECUTE PROCEDURE",
                   "EXECUTE STATEMENT", "FOR EXECUTE STATEMENT"};
          if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        }
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdSessionManagement) == FeatureStatus::Available)
          words.insert(words.end(), {"SET DECFLOAT ROUND", "SET DECFLOAT TRAPS TO", "SET TIME ZONE", "ALTER SESSION RESET"});
      }
      if (dialect == Dialect::SQLServer) words.push_back("DENY");
      if (!routineHeader && (dialect == Dialect::MySQL || dialect == Dialect::MariaDB))
        words.push_back("SIGNAL");
      if (!routineHeader && dialect == Dialect::MySQL) words.push_back("LOAD DATA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlDo))
        words.push_back("DO");
      if (mysql(dialect) || dialect == Dialect::SQLite) words.push_back("REPLACE INTO");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachUpsert))
        words.push_back("UPSERT INTO");
      if (dialect == Dialect::SQLite)
        for (auto word : {"VACUUM", "ANALYZE", "REINDEX", "PRAGMA"}) words.push_back(word);
      if (dialect == Dialect::Oracle || (dialect == Dialect::PostgreSQL &&
                                       options.language.extension == SqlExtension::None))
        words.push_back("LOCK TABLE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.insert(words.end(), {"CREATE POLICY", "ALTER POLICY", "DROP POLICY"});
      if (!routineHeader && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None)
        words.insert(words.end(), {"ANALYZE", "CHECKPOINT", "CLUSTER"});
      if (dialect!=Dialect::SQLite && dialect!=Dialect::TiDB && dialect!=Dialect::Firebird)
        words.push_back(dialect==Dialect::SQLServer?"EXEC":"CALL");
      if (dialect == Dialect::TiDB)
        words.insert(words.end(), {"ADMIN SHOW DDL", "RECOVER TABLE", "FLASHBACK TABLE", "FLASHBACK DATABASE"});
      if (featureStatus(dialect, options.language, SqlFeature::TiDbIndexAdvisor) == FeatureStatus::Available)
        words.push_back("RECOMMEND INDEX");
      if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None)
        words.push_back("MERGE INTO");
      if (options.language.extension == SqlExtension::StarRocks)
        words.insert(words.end(), {"CREATE MATERIALIZED VIEW", "ALTER MATERIALIZED VIEW",
                                   "REFRESH EXTERNAL TABLE",
                                   "REFRESH MATERIALIZED VIEW", "CANCEL REFRESH MATERIALIZED VIEW",
                                   "DROP MATERIALIZED VIEW", "SHOW MATERIALIZED VIEWS",
                                   "SHOW ALTER MATERIALIZED VIEW", "SHOW CREATE MATERIALIZED VIEW"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"REFRESH TABLE", "REFRESH DATABASE", "REFRESH CATALOG",
                                   "BUILD INDEX", "CANCEL BUILD INDEX ON", "SHOW BUILD INDEX"});
      if (detail::dorisPolicyAvailable(options.language, InspectionKind::DorisAnalyzers))
        words.insert(words.end(), {"CREATE INVERTED INDEX", "DROP INVERTED INDEX", "SHOW INVERTED INDEX"});
      if (dialect == Dialect::H2) words.insert(words.end(), {"MERGE INTO", "EXPLAIN"});
      if (mysql(dialect)) for(auto word:{"DELIMITER","SHOW","DESCRIBE","EXPLAIN"}) words.push_back(word);
      if ((dialect == Dialect::MySQL || (dialect == Dialect::SQLServer && !routineHeader)) &&
          options.language.extension == SqlExtension::None)
        words.push_back("USE");
      if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
        words.insert(words.end(), {"EXPLAIN", "LISTEN", "NOTIFY", "UNLISTEN", "REINDEX"});
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresRepack) == FeatureStatus::Available)
          words.push_back("REPACK");
        if (!routineHeader &&
            featureStatus(dialect, options.language, SqlFeature::PostgresWalWait) == FeatureStatus::Available)
          words.push_back("WAIT FOR LSN");
        if (!routineHeader && options.language.extension == SqlExtension::None)
          words.insert(words.end(), {"CREATE VIEW", "CREATE OR REPLACE VIEW", "CREATE RECURSIVE VIEW",
                                     "CREATE TEMP VIEW", "ALTER VIEW", "DROP VIEW"});
        if (!routineHeader)
          words.insert(words.end(), {"REFRESH MATERIALIZED VIEW", "CREATE EXTENSION", "ALTER EXTENSION", "DROP EXTENSION"});
        if (!routineHeader)
          for (auto word : {"PREPARE", "EXECUTE", "DEALLOCATE", "DECLARE", "FETCH", "MOVE", "CLOSE"})
            words.push_back(word);
      }
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
      if (dialect == Dialect::SQLServer) {
        words.insert(words.end(), {"OPEN", "FETCH", "CLOSE", "DEALLOCATE"});
        if (!routineHeader || !routine.ast.function) words.push_back("PRINT");
      }
      if (dialect==Dialect::SQLServer || (routineHeader && dialect!=Dialect::Firebird)) words.push_back("DECLARE");
      if (routineHeader) {
        words.push_back("WHILE");
        if (dialect != Dialect::Firebird || routine.ast.function) words.push_back("RETURN");
        if (routine.ast.firebirdModule && !routine.ast.firebirdModule->outputs.empty()) words.push_back("SUSPEND");
        if (routine.ast.firebirdModule) {
          words.push_back("EXIT");
          if (routine.ast.cursors.size() > 1) words.insert(words.end(), {"OPEN", "FETCH", "CLOSE"});
        }
        if (dialect != Dialect::SQLServer && routineSite.statement)
          ifStatementCompletion();
        else
          words.push_back("IF");
        if (routineSite.closingKeyword)
          endRoutineBlockCompletion(*routineSite.closingKeyword, false);
        else
          words.push_back("END");
        if (mysql(dialect)) {
          for (auto word : {"LOOP", "REPEAT", "LEAVE", "ITERATE", "SIGNAL", "RESIGNAL", "GET DIAGNOSTICS"})
            words.push_back(word);
          if (!routine.ast.function && (dialect==Dialect::MySQL || dialect==Dialect::MariaDB))
            for (auto word:{"PREPARE","EXECUTE","DEALLOCATE PREPARE"}) words.push_back(word);
          if (visibleRoutineScope())
            for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        }
        else if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
          for (auto word : {"FOR", "LOOP", "EXIT WHEN", "CONTINUE WHEN"}) words.push_back(word);
        if (dialect == Dialect::Oracle && visibleRoutineScope())
          for (auto word : {"OPEN", "FETCH", "CLOSE"}) words.push_back(word);
        if (dialect == Dialect::PostgreSQL) {
          words.push_back("GET DIAGNOSTICS");
          for (auto word : {"OPEN", "FETCH", "MOVE", "CLOSE"}) words.push_back(word);
        }
      }
    }
    if (expect == Expect::QueryStart) {
      words={"SELECT","WITH"};
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL || dialect == Dialect::H2)
        words.push_back("TABLE");
      if (dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL ||
          dialect == Dialect::SQLite || dialect == Dialect::H2)
        words.push_back("VALUES");
    }
    if ((expect == Expect::Statement || expect == Expect::QueryStart) &&
        options.language.extension == SqlExtension::DuckDb) {
      words.push_back("FROM");
      if (expect == Expect::Statement && !routineHeader) {
        words.push_back("DESCRIBE");
        words.push_back("SUMMARIZE");
        // Offer the actual DuckDB spelling when the typed prefix has already
        // diverged. Leave the original text untouched until acceptance.
        if (fold(prefix) == "SUMMARIS" || fold(prefix) == "SUMMARISE") {
          const bool lower = options.keywordCase == KeywordCase::Lower ||
              (options.keywordCase == KeywordCase::Preserve && prefix != fold(prefix));
          add("SUMMARIZE", lower ? "summarize" : "SUMMARIZE", "DuckDB column statistics",
              CompletionKind::Keyword, 150, std::string::npos, 0, result.replacement, "SUMMARISE");
        }
      }
    }
    if (before.size() >= 2 && wordAt(before, before.size() - 2, "GROUP") &&
        wordAt(before, before.size() - 1, "BY")) {
      const auto grouping = featureStatus(dialect, options.language, SqlFeature::PostgresGroupingQuantifier);
      if (grouping == FeatureStatus::Available) {
        add("ALL", "ALL ", "retain duplicate grouping sets", CompletionKind::Keyword, 145);
        add("DISTINCT", "DISTINCT ", "remove duplicate grouping sets", CompletionKind::Keyword, 145);
      } else if (featureStatus(dialect, options.language, SqlFeature::OracleGroupingAll) == FeatureStatus::Available) {
        add("ALL", "ALL", "derive grouping keys from eligible SELECT expressions", CompletionKind::Keyword, 145);
      } else if (options.language.extension == SqlExtension::ClickHouse ||
                 options.language.extension == SqlExtension::DuckDb) {
        words.push_back("ALL");
      }
      words.erase(std::remove(words.begin(), words.end(), "DISTINCT"), words.end());
    }
    if (expect == Expect::CreateObject) {
      words={"TABLE","VIEW","INDEX"};
      if (before.size() == 1 && wordAt(before, 0, "CREATE") &&
          featureStatus(dialect, options.language, SqlFeature::SqlServerCreateOrAlter) == FeatureStatus::Available) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind != TokenKind::Word || fold(next->value) != "OR")
          words.emplace_back("OR ALTER");
      }
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"SPATIAL INDEX", "BITMAP INDEX"});
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::MySqlSpecialIndex)) {
        words.push_back("FULLTEXT INDEX");
        words.push_back("SPATIAL INDEX");
      }
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody))
        words.insert(words.end(), {"FUNCTION", "PROCEDURE", "TRIGGER"});
      else if (dialect == Dialect::SQLite)
        words.push_back("TRIGGER");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::DuckDbMacros))
        words.insert(words.end(), {"MACRO", "FUNCTION"});
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB) words.push_back("EVENT");
      if(dialect!=Dialect::SQLite) words.push_back("SCHEMA");
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OceanBaseTableGroup))
        words.push_back("TABLEGROUP");
      if(mysql(dialect) || dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)words.push_back("DATABASE");
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::SQLServer)for(auto w:{"SEQUENCE","TYPE"})words.push_back(w);
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle)words.push_back("MATERIALIZED VIEW");
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
          !before.empty() && wordAt(before, before.size() - 1, "CREATE"))
        words.insert(words.end(), {"OR REPLACE VIEW", "TEMP VIEW", "TEMPORARY VIEW", "RECURSIVE VIEW"});
      if(dialect==Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension))
        words.push_back("EXTENSION");
      if(dialect==Dialect::Oracle || dialect==Dialect::SQLServer)words.push_back("SYNONYM");
      if(dialect==Dialect::Oracle)words.push_back("PACKAGE");
      if(mysql(dialect) && dialect!=Dialect::TiDB)words.push_back("EVENT");
      if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
        words.insert(words.end(),{"ALGORITHM","DEFINER","SQL SECURITY"});
    }
    if (!caseFrames.empty()) {
      words={"CASE","AND","OR","NOT","NULL","IS NULL","IS NOT NULL","IN","EXISTS","BETWEEN","LIKE","TRUE","FALSE"};
      if (dialect==Dialect::PostgreSQL) words.push_back("ILIKE");
    }
    if (expect == Expect::Expression && dialect == Dialect::Firebird && !quotedPrefix && qualifier.empty()) {
      if (!prefix.empty() && prefix.front() == '_')
        for (const auto *name : {"_ASCII", "_UTF8", "_ISO8859_1", "_UNICODE_FSS", "_OCTETS", "_NONE"})
          add(name, std::string(name) + " ", "Firebird literal character set", CompletionKind::Keyword, 115);
      if (routine.ast.firebirdModule)
        add("RDB$ERROR", "RDB$ERROR()", "Firebird exception details", CompletionKind::Function, 135, 10);
      for (const auto &value : firebirdContextVariables)
        if ((!value.psqlOnly || routine.ast.firebirdModule) && (!value.relationTriggerOnly ||
            (routine.ast.firebirdModule && routine.ast.firebirdModule->trigger &&
             !routine.ast.firebirdModule->trigger->databaseEvent)))
          add(std::string(value.name), std::string(value.name), "Firebird context variable", CompletionKind::Keyword, 134);
    }
    if (expect == Expect::Expression && options.language.extension == SqlExtension::CockroachDb &&
        !quotedPrefix && qualifier.empty()) {
      const bool hasParen = openingParenthesisFollows();
      add("ANNOTATE_TYPE", hasParen ? "ANNOTATE_TYPE" : "ANNOTATE_TYPE()", "CockroachDB 类型标注",
          CompletionKind::Function, 134, hasParen ? 13 : 14);
    }
    if (expect == Expect::Expression && dialect == Dialect::Db2 && !quotedPrefix && qualifier.empty())
      for (const auto &reg : db2Registers)
        add(std::string(reg.name), std::string(reg.name), "Db2 special register", CompletionKind::Keyword, 130);
    if (expect == Expect::Expression && dialect == Dialect::MariaDB && !quotedPrefix && qualifier.empty() &&
        featureStatus(dialect, options.language, SqlFeature::MariaDbSequences) == FeatureStatus::Available) {
      for (auto phrase : {"NEXT VALUE FOR", "PREVIOUS VALUE FOR"})
        add(phrase, std::string(phrase) + " ", "MariaDB sequence value", CompletionKind::Keyword, 135);
      for (auto function : {"NEXTVAL", "LASTVAL", "SETVAL"})
        add(function, std::string(function) + "()", "MariaDB sequence function", CompletionKind::Function, 135,
            std::char_traits<char>::length(function) + 1);
    }
    if (expect == Expect::Type) {
      words = {"INTEGER", "SMALLINT", "BIGINT", "DECIMAL",  "NUMERIC",
               "VARCHAR", "CHAR",     "DATE",   "TIMESTAMP"};
      if (mysql(dialect))
        for (auto w : {"INT", "TEXT", "DATETIME", "JSON", "DOUBLE", "BOOLEAN"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL)
        for (auto w : {"TEXT", "JSONB", "JSON", "BOOLEAN", "UUID", "BYTEA",
                       "TIMESTAMPTZ"})
          words.push_back(w);
      if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::CockroachDb)
        words.insert(words.end(), {"STRING", "BYTES", "BLOB", "INT", "INT2", "INT4", "INT8", "INT64", "VECTOR"});
      if (isDorisGrammar(options.language.extension))
        words.insert(words.end(), {"LARGEINT", "TINYINT", "FLOAT", "STRING", "DATEV2", "DATETIMEV2", "DECIMALV3", "HLL", "BITMAP"});
      if (options.language.extension == SqlExtension::Redshift)
        words.insert(words.end(), {"SUPER", "VARBYTE", "VARBINARY", "BINARY VARYING"});
      if (dialect == Dialect::Db2)
        words.insert(words.end(), {"DECFLOAT", "REAL", "DOUBLE", "BOOLEAN", "TIME", "CLOB", "BLOB", "XML"});
      if (dialect == Dialect::Firebird) {
        words.insert(words.end(), {"FLOAT", "DOUBLE PRECISION", "BOOLEAN", "TIME", "BLOB"});
        if (featureStatus(dialect, options.language, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
          words.insert(words.end(), {"INT128", "DECFLOAT", "TIME WITH TIME ZONE", "TIMESTAMP WITH TIME ZONE"});
      }
      if (dialect == Dialect::Oracle)
        words = {"NUMBER",      "VARCHAR2",  "NVARCHAR2", "CHAR",
                 "DATE",        "TIMESTAMP", "CLOB",      "BLOB",
                 "PLS_INTEGER", "BOOLEAN"};
      if (options.language.extension == SqlExtension::Dameng)
        words.insert(words.end(), {"INTERVAL", "TIME", "DATETIME", "TIME WITH TIME ZONE", "DATETIME WITH TIME ZONE",
                                   "TIMESTAMP WITH TIME ZONE", "TIMESTAMP WITH LOCAL TIME ZONE"});
      if (dialect == Dialect::SQLServer)
        for (auto w : {"INT", "TINYINT", "FLOAT", "REAL", "NVARCHAR", "NCHAR", "BIT", "TIME",
                       "DATETIME", "DATETIME2", "SMALLDATETIME", "DATETIMEOFFSET", "BINARY",
                       "UNIQUEIDENTIFIER", "VARBINARY", "MONEY", "SMALLMONEY", "HIERARCHYID", "XML"})
          words.push_back(w);
      if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
          options.language.sqlServerAtLeast(17))
        words.push_back("JSON");
    }
    if (expect == Expect::Type && dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        !prefix.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      for (const auto *name : {"vector", "halfvec", "sparsevec"})
        add(name, name, "pgvector extension type", CompletionKind::Type, 115);
    }
    if (expect == Expect::Type && castTypeSlot && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(0);
      return;
    }
    if(expect==Expect::Type && castTypeSlot && dialect==Dialect::MySQL)words=mysqlCastTypeNames();
    const ExpectedTokenSet *activeExpected =
        aliasExpectedTokens ? &*aliasExpectedTokens
                            : (parsed ? &parsed->expectedTokens : nullptr);
    const bool useExpectedKeywords =
        expect != Expect::Type && expect != Expect::Statement &&
        expect != Expect::QueryStart && activeExpected &&
        !activeExpected->keywords.empty();
    auto leadingKeywordToken = [](std::string_view phrase) {
      const auto space = phrase.find(' ');
      return asciiUpper(space == std::string_view::npos ? phrase : phrase.substr(0, space));
    };
    for (const auto &w : words) {
      if (expect == Expect::Type)
        add(w, w, "data type", CompletionKind::Type, 130);
      else {
        int prio = 40;
        if (expect == Expect::Statement || expect == Expect::QueryStart)
          prio = (w == "SELECT" ? 180 : (w == "CREATE" || w == "RETURN" ? 140 : 120));
        else if (useExpectedKeywords &&
                 activeExpected->containsKeyword(leadingKeywordToken(w)))
          prio = 95;
        grammarKeyword(w, "keyword", prio);
      }
    }
  }

} // namespace quesail::sql::compiler::completion_detail
