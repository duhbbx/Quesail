#include "printer_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include <cstdint>
namespace quesail::sql::compiler::printer_detail {


void Printer::sqlServerCursor(const ModelStatement &q) {
    if (!mssql() || program.sourceDialect != dialect)
      fail("Transact-SQL cursors require the source cursor semantics");
    const auto &cursor = *q.ext().sqlServerCursor;
    using Action = SqlServerCursorAction;
    using Scope = SqlServerCursorScope;
    using Scroll = SqlServerCursorScroll;
    using Storage = SqlServerCursorStorage;
    using Access = SqlServerCursorAccess;
    using Tail = SqlServerCursorTail;
    const auto variable = [&](std::string_view original, std::uint32_t id) {
      if (id) {
        if (id >= options.localNames.size() || options.localNames[id].name.empty())
          fail("cursor operation has an unresolved local variable");
        parameter("@" + options.localNames[id].name);
      } else {
        parameter(original);
      }
    };
    const auto name = [&] {
      if (cursor.reference == CursorReferenceKind::Global) put("GLOBAL ");
      if (cursor.reference == CursorReferenceKind::Variable) variable(cursor.name, cursor.localSymbol);
      else identifier(cursor.name);
    };
    if (cursor.action == Action::DeclareVariable) {
      put("DECLARE ");
      name();
      put(" CURSOR");
      return;
    }
    if (cursor.action == Action::Declare || cursor.action == Action::Assign) {
      if (!q.source || query(q.source).kind != StatementKind::Select)
        fail("cursor declaration is missing its SELECT");
      put(cursor.action == Action::Declare ? "DECLARE " : "SET ");
      name();
      if (cursor.action == Action::Assign) put(" =");
      if (cursor.insensitive) put(" INSENSITIVE");
      if (cursor.isoScroll) put(" SCROLL");
      put(" CURSOR");
      if (cursor.scope == Scope::Local) put(" LOCAL");
      if (cursor.scope == Scope::Global) put(" GLOBAL");
      if (cursor.scroll == Scroll::ForwardOnly) put(" FORWARD_ONLY");
      if (cursor.scroll == Scroll::Scroll) put(" SCROLL");
      switch (cursor.storage) {
      case Storage::Default: break;
      case Storage::Static: put(" STATIC"); break;
      case Storage::Keyset: put(" KEYSET"); break;
      case Storage::Dynamic: put(" DYNAMIC"); break;
      case Storage::FastForward: put(" FAST_FORWARD"); break;
      }
      switch (cursor.access) {
      case Access::Default: break;
      case Access::ReadOnly: put(" READ_ONLY"); break;
      case Access::ScrollLocks: put(" SCROLL_LOCKS"); break;
      case Access::Optimistic: put(" OPTIMISTIC"); break;
      }
      if (cursor.typeWarning) put(" TYPE_WARNING");
      put(" FOR ");
      statement(q.source);
      if (cursor.tail == Tail::ReadOnly) put(" FOR READ ONLY");
      if (cursor.tail == Tail::Update) {
        put(" FOR UPDATE");
        if (!cursor.updateColumns.empty()) {
          put(" OF ");
          separated(cursor.updateColumns, [&](const auto &column) { this->name(column); });
        }
      }
      return;
    }
    switch (cursor.action) {
    case Action::Open: put("OPEN "); break;
    case Action::Close: put("CLOSE "); break;
    case Action::Deallocate: put("DEALLOCATE "); break;
    case Action::Fetch:
      put("FETCH ");
      if (cursor.fetch) {
        const auto *direction = pgCursorDirectionName(*cursor.fetch);
        if (!direction) fail("invalid cursor fetch direction");
        put(direction);
        if (cursor.offset) put(" " + std::to_string(*cursor.offset));
        if (cursor.offsetVariable) {
          put(" ");
          variable(*cursor.offsetVariable, cursor.offsetSymbol);
        }
        put(" FROM ");
      }
      break;
    default: fail("invalid cursor command");
    }
    name();
    if (!cursor.destinations.empty()) {
      if (cursor.destinationSymbols.size() != cursor.destinations.size())
        fail("invalid cursor destinations");
      put(" INTO ");
      for (std::size_t i = 0; i < cursor.destinations.size(); ++i) {
        if (i) put(", ");
        variable(cursor.destinations[i], cursor.destinationSymbols[i]);
      }
    }
  }

void Printer::returning(const ModelStatement &q) {
    if (q.ext().cockroachReturningNothing) {
      if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachReturningNothing) ||
          program.sourceExtension != targetExtension || !q.returning.empty() || q.ext().outputInto)
        fail("RETURNING NOTHING requires native CockroachDB write output");
      put(" RETURNING NOTHING");
      return;
    }
    if (q.ext().outputInto) {
      if (!mssql()) fail("target cannot preserve OUTPUT INTO");
      const auto &sink=*q.ext().outputInto;
      put(" OUTPUT ");
      projections(q,sink.projections);
      put(" INTO ");
      if (!sink.tableVariable.empty()) {
        if (!sink.table.empty() || sink.tableVariable.size()<2 || sink.tableVariable.front()!='@')
          fail("invalid OUTPUT table variable",DiagnosticCode::InvalidQueryShape);
        parameter(sink.tableVariable);
      } else {
        if (sink.table.empty() || sink.table.size()>3)
          fail("invalid OUTPUT INTO table",DiagnosticCode::InvalidQueryShape);
        name(sink.table);
      }
      if (!sink.columns.empty()) {
        put(" (");
        separated(sink.columns,[&](const auto &column) { identifier(column); });
        put(")");
      }
    }
    if (q.returning.empty())
      return;
    if ((dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) &&
        dialect != program.sourceDialect)
      fail("MariaDB RETURNING requires the original write and result-set semantics");
    if (q.ext().postgresReturning && (!pg() || dialect != program.sourceDialect))
      fail("PostgreSQL RETURNING requires the source row-version output semantics");
    if (q.ext().firebirdReturning && (!firebird() || program.sourceDialect != dialect))
      fail("Firebird RETURNING requires native row-version output semantics");
    put(mssql() ? " OUTPUT " : " RETURNING ");
    if (q.ext().postgresReturning && !q.ext().postgresReturning->aliases.empty()) {
      const auto &aliases = q.ext().postgresReturning->aliases;
      if (aliases.size() > 2 || (aliases.size() == 2 && (aliases[0].version == aliases[1].version || aliases[0].name == aliases[1].name)))
        fail("duplicate PostgreSQL RETURNING row alias", DiagnosticCode::InvalidQueryShape);
      put("WITH (");
      separated(aliases, [&](const auto &alias) {
        put(alias.version == DmlRowVersion::Old ? "OLD AS " : "NEW AS ");
        identifier(alias.name);
      });
      put(") ");
    }
    projections(q, q.returning);
    if (!q.returningInto.empty() && !oracle())
      fail("Oracle RETURNING destinations require native PL/SQL or client bind semantics");
    if (oracle()) {
      if (q.returningInto.empty())
        fail("Oracle RETURNING needs INTO bindings");
      put(q.ext().oracleBulkReturning ? " BULK COLLECT INTO " : " INTO ");
      separated(q.returningInto, [&](auto e) { expr(q, e); });
    }
  }

void Printer::target(const ModelStatement &q, bool withAlias) {
    const auto &t = q.targetReference ? q.targetReference : q.target;
    if (!t)
      fail("statement has no target", DiagnosticCode::InvalidQueryShape);
    if (t->name.empty() && oracle() && program.sourceDialect == dialect && withAlias &&
        q.kind == StatementKind::Update && q.targetTable && q.tables.at(*q.targetTable).query) {
      table(q, *q.targetTable);
      return;
    }
    const bool partitionAfterAlias = dialect == referenceEngineDialect(CoreReferenceEngine::MySql) && q.kind == StatementKind::Delete;
    tableName(*t, partitionAfterAlias, true);
    if (q.kind == StatementKind::Merge) sqlServerTableHints(*t);
    if (withAlias && !t->alias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(t->alias);
    }
    if (partitionAfterAlias) partitionSelection(*t);
    indexHints(*t);
    if (q.kind != StatementKind::Merge) sqlServerTableHints(*t);
  }

void Printer::mySqlFileFormat(const MySqlFileFormat &format) {
    if (format.characterSet) {
      put(" CHARACTER SET ");
      identifier(*format.characterSet);
    }
    bool emittedFields = false, emittedLines = false;
    for (const auto &delimiter : format.delimiters) {
      const auto clause = mySqlFileDelimiterName(delimiter.kind);
      const bool lines = mySqlLineDelimiter(delimiter.kind);
      if (clause.empty() || (!lines && emittedLines))
        fail("invalid MySQL file delimiter order", DiagnosticCode::InvalidQueryShape);
      put(lines && !emittedLines ? " LINES " : !lines && !emittedFields ? " FIELDS " : " ");
      put(clause);
      put(" ");
      literal(delimiter.value);
      emittedLines |= lines;
      emittedFields |= !lines;
    }
  }

void Printer::mySqlVariableDestination(const ModelStatement &q, MySqlIntoPlacement placement) {
    if (!q.ext().mysqlSelectInto) return;
    const auto &into = *q.ext().mysqlSelectInto;
    const auto destination = (q.setOperation || q.ext().mySqlQueryGroup) && into.placement == MySqlIntoPlacement::Projection
        ? MySqlIntoPlacement::Trailing : into.placement;
    if (destination != placement) return;
    put(" INTO ");
    separated(into.targets, [&](const auto &target) {
      if (target.userVariable) {
        if (target.localSymbol || !isCanonicalMySqlUserVariable(target.name))
          fail("invalid MySQL user variable destination", DiagnosticCode::InvalidQueryShape);
        put(target.name);
        return;
      }
      if (!target.localSymbol || target.localSymbol >= options.localNames.size() ||
          options.localNames[target.localSymbol].name.empty())
        fail("unbound MySQL local destination", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[target.localSymbol].name);
    });
  }

void Printer::mySqlLoadData(const ModelStatement &q) {
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || !q.ext().mysqlLoadData)
      fail("LOAD DATA requires native MySQL file and row handling");
    const auto &load = *q.ext().mysqlLoadData;
    put("LOAD DATA");
    if (load.priority == MySqlLoadPriority::Low) put(" LOW_PRIORITY");
    else if (load.priority == MySqlLoadPriority::Concurrent) put(" CONCURRENT");
    if (load.local) put(" LOCAL");
    put(" INFILE ");
    literal(load.filePath);
    if (load.duplicates == MySqlLoadDuplicates::Replace) put(" REPLACE");
    else if (load.duplicates == MySqlLoadDuplicates::Ignore) put(" IGNORE");
    put(" INTO TABLE ");
    target(q, false);
    mySqlFileFormat(load.format);
    if (load.skipRows) {
      put(" IGNORE ");
      put(std::to_string(*load.skipRows));
      put(" ROWS");
    }
    if (load.inputFields) {
      put(" (");
      separated(*load.inputFields, [&](const MySqlLoadField &field) {
        if (field.column && *field.column < q.columns.size() && field.userVariable.empty())
          identifier(q.columns[*field.column]);
        else if (!field.column && isCanonicalMySqlUserVariable(field.userVariable))
          parameter(field.userVariable, true);
        else fail("invalid LOAD DATA input field", DiagnosticCode::InvalidQueryShape);
      });
      put(")");
    }
    if (!q.assignments.empty()) {
      put(" SET ");
      assignments(q, q.assignments);
    }
  }

void Printer::top(const ModelStatement &q) {
    if (dameng() && q.kind == StatementKind::Select && q.limitSyntax == LimitSyntax::Top) {
      put("TOP (");
      expr(q, q.limit, ExpressionRoot::Delimited);
      put(")");
      if (q.limitUnit == RowLimitUnit::Percent) put(" PERCENT");
      if (q.limitWithTies) put(" WITH TIES");
      put(" ");
    } else if (mssql() && q.limit && !q.offset) {
      put("TOP (");
      expr(q, q.limit, ExpressionRoot::Delimited);
      put(")");
      if (q.limitUnit == RowLimitUnit::Percent) put(" PERCENT");
      if (q.limitWithTies) put(" WITH TIES");
      put(" ");
    }
  }

void Printer::mySqlTrailingLocks(const ModelStatement &q, std::size_t outerLocks) {
    const auto count = mySqlRowLockSuffixCount(q);
    if (!count) return;
    if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
      fail("query tail locks require their native MySQL scope");
    const auto *leaf = &q;
    std::size_t depth = 0;
    while (const auto input = mySqlRowLockInput(*leaf)) {
      tick();
      if (++depth >= options.maxNesting) fail("excessive query nesting for row locks", DiagnosticCode::ResourceLimit);
      leaf = &query(input);
    }
    if (outerLocks > leaf->rowLocks.size() || count > leaf->rowLocks.size() - outerLocks)
      fail("invalid MySQL locking suffix", DiagnosticCode::InvalidQueryShape);
    const auto end = leaf->rowLocks.size() - outerLocks;
    emitRowLocks(leaf->rowLocks, end - count, end);
  }

void Printer::setQuery(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into) {
    const auto &set = *q.setOperation;
    const auto tailLocks = set.mySqlTrailingRowLocks;
    if (set.mySqlSharedCtes && (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || targetExtension != SqlExtension::None))
      fail("shared MySQL WITH bindings between set operands require native output semantics");
    if (set.recursive && (q.limit || q.offset) && dialect != program.sourceDialect &&
        hasFeatureGrammar(program.sourceProfile(), SqlFeature::BoundedRecursiveUnion))
      fail("recursive CTE LIMIT needs the source engine's bounded recursion semantics");
    const DialectProfile target{dialect, targetExtension};
    if (set.all && !supportsSetAll(target, set.kind))
      fail("target does not support ALL for this set operator");
    auto operand = [&](QueryId id, bool right) {
      const auto &child = query(id);
      const auto skippedLocks = right ? outerLocks + tailLocks : 0;
      const bool prefixLimit = firebird() && child.limitSyntax == LimitSyntax::FirebirdFirstSkip;
      bool grouped = !child.ctes.empty() || !child.orderBy.empty() ||
                     child.rowNumberRange || (!prefixLimit && (child.offset || (child.limit && !mssql()))) ||
                     child.rowLocks.size() > skippedLocks || child.ext().damengReadOnly || child.ext().sqlServerOutput.has_value() ||
                     mySqlRowLockSuffixCount(child) != 0;
      if (child.setOperation) {
        const auto priority = setPriority(child.setOperation->kind),
                   parent = setPriority(set.kind);
        grouped |= right ? priority <= parent : priority < parent;
      }
      if (grouped && sqlite())
        fail("grouped set operand needs an explicit SQLite derived-query "
             "wrapper");
      if (grouped)
        put("(");
      statement(id, skippedLocks, right ? nullptr : into);
      if (grouped)
        put(")");
    };
    operand(set.left, false);
    put(set.kind == SetKind::Union       ? " UNION "
        : set.kind == SetKind::Intersect ? " INTERSECT "
        : ((oracle() && !dameng()) || dialectPrinterTraits(dialect).isOceanBaseEngine) ? " MINUS "
                                         : " EXCEPT ");
    if (set.all)
      put("ALL ");
    operand(set.right, true);
    order(q);
    if (mssql() && q.limit && !q.offset)
      fail("SQL Server set LIMIT/TOP requires an explicit derived-query "
           "wrapper");
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q);
    mySqlTrailingLocks(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
  }

void Printer::rankedDistinctSelection(const ModelStatement &q) {
    const auto &ranking = *q.distinctSelection;
    if ((!oracle() && !mssql() && dialect != referenceEngineDialect(CoreReferenceEngine::MySql)) || !q.from ||
        ranking.partitionKeys.empty() || ranking.orderKeys.empty() || ranking.orderKeys.size() != q.orderBy.size())
      fail("invalid target ranking rewrite for DISTINCT ON", DiagnosticCode::InvalidQueryShape);
    const std::string derived = "nvd_ranked_rows";
    const std::string rank = "nvd_row_rank";
    const auto projectionName = [](std::size_t index) { return "nvd_result_" + std::to_string(index + 1); };
    const auto orderName = [](std::size_t index) { return "nvd_order_" + std::to_string(index + 1); };
    const auto qualifiedColumn = [&](const std::string &column) {
      identifier(derived);
      put(".");
      identifier(column);
    };
    const auto orderBy = [&](const auto &emitKey) {
      put(" ORDER BY ");
      for (std::size_t index = 0; index < q.orderBy.size(); ++index) {
        tick();
        if (index) put(", ");
        const auto &item = q.orderBy[index];
        const bool nullFirst = item.nulls.empty() ? item.descending : item.nulls == "FIRST";
        if (!oracle() && nullFirst == item.descending) {
          put("CASE WHEN ");
          emitKey(index);
          put(nullFirst ? " IS NULL THEN 0 ELSE 1 END, " : " IS NULL THEN 1 ELSE 0 END, ");
        }
        emitKey(index);
        if (item.descending) put(" DESC");
        if (oracle() && !item.nulls.empty()) put(nullFirst ? " NULLS FIRST" : " NULLS LAST");
      }
    };
    put("SELECT ");
    top(q);
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      tick();
      if (index) put(", ");
      const auto &entry = q.projections[index];
      const auto &value = expression(q, entry.expression);
      if (value.kind != ExprKind::Name || value.name.empty())
        fail("invalid DISTINCT ON output binding", DiagnosticCode::InvalidQueryShape);
      qualifiedColumn(projectionName(index));
      put(" AS ");
      identifier(entry.alias.empty() ? value.name.back() : entry.alias);
    }
    put(" FROM (SELECT ");
    for (std::size_t index = 0; index < q.projections.size(); ++index) {
      if (index) put(", ");
      expr(q, q.projections[index].expression, ExpressionRoot::Delimited);
      put(" AS ");
      identifier(projectionName(index));
    }
    for (std::size_t index = 0; index < ranking.orderKeys.size(); ++index) {
      put(", ");
      expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited);
      put(" AS ");
      identifier(orderName(index));
    }
    put(", ROW_NUMBER() OVER (PARTITION BY ");
    separated(ranking.partitionKeys, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    orderBy([&](std::size_t index) { expr(q, ranking.orderKeys[index], ExpressionRoot::Delimited); });
    put(") AS ");
    identifier(rank);
    put(" FROM ");
    relation(q, q.from);
    where(q);
    put(") ");
    identifier(derived);
    put(" WHERE ");
    qualifiedColumn(rank);
    put(" = 1");
    orderBy([&](std::size_t index) { qualifiedColumn(orderName(index)); });
    pagination(q);
  }

void Printer::selectAssignment(const ModelStatement &q) {
    if (!q.ext().oracleBulkSelectInto.empty()) {
      if (!oracle() || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
          program.sourceExtension != SqlExtension::None || q.selectInto)
        fail("SELECT BULK COLLECT INTO requires native Oracle PL/SQL");
      put(" BULK COLLECT INTO ");
      separated(q.ext().oracleBulkSelectInto, [&](auto id) { expr(q, id); });
      return;
    }
    if (!q.selectInto) return;
    const auto &assignment = *q.selectInto;
    put(pg() && assignment.mode == SelectIntoMode::ExactlyOne ? " INTO STRICT " : " INTO ");
    auto field = assignment.fields.begin();
    std::size_t index = 0;
    separated(assignment.targets, [&](auto id) {
      if (!id || id >= options.localNames.size() || options.localNames[id].name.empty())
        fail("unbound SELECT INTO target in routine generation", DiagnosticCode::InvalidQueryShape);
      identifier(options.localNames[id].name);
      if (field != assignment.fields.end() && field->target == index) {
        const bool mariaDbField = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect == dialect &&
                                  field->path.size() == 1;
        const bool firebirdField = firebird() && q.context.firebirdDmlTrigger && field->path.size() == 1;
        if ((!oracle() && !pg() && !mariaDbField && !firebirdField) || field->path.empty())
          fail("invalid SELECT INTO record field for target", DiagnosticCode::InvalidQueryShape);
        for (const auto &member : field->path) {
          put(".");
          identifier(member);
        }
        ++field;
      }
      ++index;
    });
    if (field != assignment.fields.end())
      fail("invalid SELECT INTO field target position", DiagnosticCode::InvalidQueryShape);
  }

void Printer::select(const ModelStatement &q, std::size_t outerLocks, const ModelDdl *into) {
    if (q.distinctSelection) {
      rankedDistinctSelection(q);
      return;
    }
    if (q.ext().h2TableCall) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect || q.tables.size() != 1 ||
          !q.tables.front().h2RowFunction || !h2TypedTable(q.tables.front().h2RowFunction->kind))
        fail("H2 CALL TABLE requires native row-source semantics");
      put("CALL ");
      table(q, 0);
      return;
    }
    if (q.setOperation) {
      setQuery(q, outerLocks, into);
      return;
    }
    if (q.ext().mySqlQueryGroup) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || targetExtension != SqlExtension::None)
        fail("grouped query tails and WITH scopes require native MySQL output semantics");
      if (q.tables.size() != 1 || !q.tables.front().query || !q.rowLocks.empty())
        fail("invalid parenthesized query input or locking placement", DiagnosticCode::InvalidQueryShape);
      put("(");
      statement(q.tables.front().query, outerLocks + q.ext().mySqlQueryGroup->trailingRowLocks);
      put(")");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      mySqlTrailingLocks(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    if (q.valuesQuery) {
      if (q.rows.empty() || (q.sqlServerValueConstructor && (!mssql() || q.limit || q.offset || !q.orderBy.empty())) ||
          (!q.sqlServerValueConstructor && dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !pg() && !sqlite() && !h2() && !db2() && !trino() && !dialectPrinterTraits(dialect).isDerbyEngine))
        fail("invalid VALUES query or dialect");
      put("VALUES ");
      separated(q.rows, [&](const auto &row) {
        if (dialect == referenceEngineDialect(CoreReferenceEngine::MySql)) put("ROW");
        put("(");
        separated(row, [&](auto cell) { expr(q, cell); });
        put(")");
      });
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      db2ReadOptions(q);
      return;
    }
    if (q.tableQuery != TableQuerySyntax::None) {
      if (q.tables.size() != 1 || q.tables.front().name.empty() ||
          (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !pg() && !h2() && !trino()) ||
          (!pg() && q.tableQuery != TableQuerySyntax::Table))
        fail("invalid TABLE-query relation or dialect");
      put(q.tableQuery == TableQuerySyntax::Only ? "TABLE ONLY " : "TABLE ");
      name(q.tables.front().name);
      if (q.tableQuery == TableQuerySyntax::IncludeDescendants) put(" *");
      order(q);
      pagination(q);
      mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
      mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
      lockingRead(q, outerLocks);
      mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
      mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
      return;
    }
    put("SELECT ");
    firebirdSelectPrefix(q);
    if (q.distinct) {
      put("DISTINCT ");
      if (!q.distinctOn.empty()) {
        if ((!pg() && !h2()) || program.sourceDialect != dialect)
          fail("DISTINCT ON requires its native row-selection semantics");
        put("ON (");
        separated(q.distinctOn, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
        put(") ");
      }
    }
    if (q.fixedJoinOrder) {
      if (!mysql()) fail("SELECT STRAIGHT_JOIN is unavailable in the target dialect");
      put("STRAIGHT_JOIN ");
    }
    top(q);
    if (!q.projections.empty() || !pg() || q.distinct)
      projections(q, q.projections);
    if (into) {
      put(" INTO ");
      name(into->name);
    }
    mySqlFileOutput(q, MySqlFileOutputPlacement::Projection);
    mySqlVariableDestination(q, MySqlIntoPlacement::Projection);
    if (!firebird()) selectAssignment(q);
    if (q.from) {
      put(" FROM ");
      relation(q, q.from);
    }
    if (q.systemTime) {
      if (!q.from || !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachHistoricalRead) ||
          program.sourceExtension != targetExtension || !q.rowLocks.empty())
        fail("AS OF SYSTEM TIME requires a native CockroachDB read");
      put(" AS OF SYSTEM TIME ");
      expr(q, q.systemTime, ExpressionRoot::Delimited);
    }
    where(q);
    if (q.hierarchy) {
      const auto &tree = *q.hierarchy;
      const auto startWith = [&] {
        if (!tree.startWith) return;
        put(" START WITH ");
        expr(q, tree.startWith, ExpressionRoot::Delimited);
      };
      const bool startFirst = tree.startWithRange.begin < tree.connectByRange.begin;
      if (startFirst) startWith();
      put(tree.noCycle ? " CONNECT BY NOCYCLE " : " CONNECT BY ");
      expr(q, tree.connectBy, ExpressionRoot::Delimited);
      if (!startFirst) startWith();
    }
    exasolSkyline(q);
    if (q.groupQuantifier && (!pg() || program.sourceDialect != dialect || q.groupByAll ||
                              (q.groupBy.empty() && q.groupingSets.empty())))
      fail("explicit grouping-set quantifiers require PostgreSQL 14 or an equivalent target rewrite");
    const auto grouping = q.groupQuantifier ?
        (q.groupQuantifier->value == GroupingQuantifier::All ? " GROUP BY ALL " : " GROUP BY DISTINCT ") :
        " GROUP BY ";
    if (q.groupByAll) {
      if (!oracle() || program.sourceDialect != dialect || !q.groupingSets.empty())
        fail("GROUP BY ALL requires native Oracle semantics or explicit inferred group keys");
      put(" GROUP BY ALL");
    } else if(!q.groupingSets.empty()) {
      if(q.groupingSets.size()>4096)fail("grouping set generation limit exceeded",DiagnosticCode::ResourceLimit);
      if(sqlite())fail("SQLite cannot represent grouping sets");
      if(mysql()) {
        bool rollup=q.groupingSets.size()==q.groupBy.size()+1 && !q.groupBy.empty();
        if(rollup)for(std::size_t i=0;i<q.groupingSets.size();++i)
          rollup &= q.groupingSets[i].size()==q.groupBy.size()-i && std::equal(q.groupingSets[i].begin(),q.groupingSets[i].end(),q.groupBy.begin());
        if(!rollup)fail("target MySQL-family syntax cannot represent these grouping sets without a relational rewrite");
        put(" GROUP BY ");separated(q.groupBy,[&](auto e){expr(q,e);});put(" WITH ROLLUP");
      } else {
        put(grouping);put("GROUPING SETS (");separated(q.groupingSets,[&](const auto &set){tick();put("(");separated(set,[&](auto e){expr(q,e);});put(")");});put(")");
      }
    } else if (!q.groupBy.empty()) {
      put(grouping);
      separated(q.groupBy, [&](auto e) { expr(q, e); });
    }
    if (q.having) {
      put(" HAVING ");
      expr(q, q.having, ExpressionRoot::Delimited);
    }
    namedWindowClause(q);
    if (q.qualify) {
      put(" QUALIFY ");
      expr(q, q.qualify, ExpressionRoot::Delimited);
    }
    order(q);
    pagination(q);
    mySqlFileOutput(q, MySqlFileOutputPlacement::BeforeLock);
    mySqlVariableDestination(q, MySqlIntoPlacement::BeforeLock);
    lockingRead(q, outerLocks);
    mySqlFileOutput(q, MySqlFileOutputPlacement::Trailing);
    mySqlVariableDestination(q, MySqlIntoPlacement::Trailing);
    sqlServerOutput(q);
    db2ReadOptions(q);
    if (firebird()) selectAssignment(q);
  }

void Printer::db2ReadOptions(const ModelStatement &q) {
    if (!q.ext().db2Read) return;
    const auto &read = *q.ext().db2Read;
    if (read.readOnly) put(" FOR READ ONLY");
    if (read.optimizeForRows) {
      put(" OPTIMIZE FOR ");
      if (!*read.optimizeForRows || *read.optimizeForRows > 2147483647u)
        fail("invalid Db2 optimization row count", DiagnosticCode::InvalidQueryShape);
      put(std::to_string(*read.optimizeForRows));
      put(*read.optimizeForRows == 1 ? " ROW" : " ROWS");
    }
    if (read.isolation) {
      const auto level = db2IsolationName(*read.isolation);
      if (level.empty()) fail("invalid Db2 isolation level", DiagnosticCode::InvalidQueryShape);
      put(" WITH ");
      put(level);
    }
    if (read.keepLocks) {
      const auto mode = db2KeepLocksName(*read.keepLocks);
      if (mode.empty() || (read.isolation != Db2Isolation::RepeatableRead &&
                           read.isolation != Db2Isolation::ReadStability))
        fail("invalid Db2 retained-lock request", DiagnosticCode::InvalidQueryShape);
      put(" USE AND KEEP ");
      put(mode);
      put(" LOCKS");
    }
  }

void Printer::sqlServerOutput(const ModelStatement &q) {
    if (!q.ext().sqlServerOutput) return;
    const auto &output = *q.ext().sqlServerOutput;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server FOR output requires native serialization or cursor semantics");
    put(" FOR ");
    put(sqlServerOutputName(output.mode));
    const auto name = [&](ExprId id) {
      if (!id) return;
      if (q.expressions.at(id).kind != ExprKind::String)
        fail("invalid SQL Server FOR output name", DiagnosticCode::InvalidQueryShape);
      put("(");
      expr(q, id);
      put(")");
    };
    name(output.rowName);
    if (output.root) {
      put(", ROOT");
      name(output.rootName);
    }
    if (output.includeNullValues) put(", INCLUDE_NULL_VALUES");
    if (output.withoutArrayWrapper) put(", WITHOUT_ARRAY_WRAPPER");
    if (output.binaryBase64) put(", BINARY BASE64");
    if (output.typedXml) put(", TYPE");
    if (output.xmlData) put(", XMLDATA");
    if (output.xmlSchema) {
      put(", XMLSCHEMA");
      name(output.schemaNamespace);
    }
    if (output.elements != XmlElementPolicy::None) {
      put(", ELEMENTS");
      if (output.elements == XmlElementPolicy::Absent) put(" ABSENT");
      else if (output.elements == XmlElementPolicy::XsiNil) put(" XSINIL");
    }
  }

void Printer::emitRowLocks(const std::vector<ModelRowLock> &locks, std::size_t begin, std::size_t end) {
    for (auto i = begin; i < end; ++i) {
      const auto &lock = locks[i];
      tick();
      const bool extended = lock.wait == RowLockWait::Forever || lock.explicitWait;
      if (extended && (!oracle() ||
          !hasFeatureGrammar({dialect, program.sourceExtension}, SqlFeature::OracleExtendedRowLockWait) ||
          lock.waitSeconds ||
          (lock.explicitWait && lock.wait != RowLockWait::Wait)))
        fail("invalid Oracle extended row locking wait", DiagnosticCode::InvalidQueryShape);
      if (lock.legacyShare) put(" LOCK IN SHARE MODE");
      else {
        put(" FOR ");
        put(rowLockStrengthName(lock.strength));
        if (!lock.targets.empty()) {
          put(" OF ");
          separated(lock.targets, [&](const auto &target) { name(target); });
        }
      }
      if (lock.wait == RowLockWait::NoWait) put(" NOWAIT");
      else if (lock.wait == RowLockWait::SkipLocked) put(" SKIP LOCKED");
      else if (lock.wait == RowLockWait::Forever) put(" WAIT FOREVER");
      else if (lock.explicitWait) {
        const auto &duration = *lock.explicitWait;
        const auto unit = rowLockWaitUnitName(duration.unit);
        if (unit.empty() || duration.interval.empty() ||
            duration.interval.find_first_not_of("0123456789") != std::string::npos ||
            duration.interval.size() > 10 ||
            (duration.interval.size() == 10 && duration.interval > "4294967295"))
          fail("invalid Oracle row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(duration.interval);
        put(" ");
        put(unit);
      } else if (lock.waitSeconds) {
        if (!numeric(*lock.waitSeconds)) fail("invalid row locking wait interval", DiagnosticCode::InvalidQueryShape);
        put(" WAIT ");
        put(*lock.waitSeconds);
      }
    }
  }

void Printer::firebirdSelectPrefix(const ModelStatement &q) {
    if (!firebird() || q.limitSyntax != LimitSyntax::FirebirdFirstSkip) return;
    const auto bound = [&](std::string_view keyword, ExprId id) {
      if (!id) return;
      const auto &value = q.expressions.at(id);
      const bool parenthesize = value.kind != ExprKind::Parameter &&
          (value.kind != ExprKind::Number || value.value.find_first_not_of("0123456789") != std::string::npos);
      put(keyword);
      if (parenthesize) put("(");
      expr(q, id, ExpressionRoot::Delimited);
      if (parenthesize) put(")");
      put(" ");
    };
    bound("FIRST ", q.limit);
    bound("SKIP ", q.offset);
  }

void Printer::pagination(const ModelStatement &q) {
    if (q.rowNumberRange) {
      if (!firebird()) fail("inclusive ROWS TO bounds require Firebird row-number semantics");
      put(" ROWS ");
      expr(q, q.rowNumberRange->first, ExpressionRoot::Delimited);
      put(" TO ");
      expr(q, q.rowNumberRange->last, ExpressionRoot::Delimited);
      return;
    }
    if (dameng() && q.limitSyntax == LimitSyntax::Top) return;
    if (dameng() && (q.limitSyntax == LimitSyntax::LimitOffset || q.limitSyntax == LimitSyntax::CommaLimit)) {
      const auto bound = [&](ExprId id) {
        const auto kind = q.expressions.at(id).kind;
        const bool enclosed = kind != ExprKind::Number && kind != ExprKind::Parameter;
        if (enclosed) put("(");
        expr(q, id, ExpressionRoot::Delimited);
        if (enclosed) put(")");
      };
      put(" LIMIT ");
      bound(q.limit);
      if (q.offset) {
        put(" OFFSET ");
        bound(q.offset);
      }
      return;
    }
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdFirstSkip) return;
    if (firebird() && q.limitSyntax == LimitSyntax::FirebirdRows) {
      if (!q.limit || q.offset) fail("invalid Firebird ROWS count", DiagnosticCode::InvalidQueryShape);
      put(" ROWS ");
      expr(q, q.limit, ExpressionRoot::Delimited);
      return;
    }
    if (trino()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
      if (q.limitWithTies) {
        put(" FETCH FIRST ");
        expr(q, q.limit);
        put(" ROWS WITH TIES");
      } else if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
      return;
    }
    if (q.limitWithTies && (pg() || oracle() || h2())) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      put(" FETCH FIRST ");
      expr(q, q.limit);
      put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS WITH TIES" : " ROWS WITH TIES");
      return;
    }
    if (mysql() || pg() || sqlite() || h2()) {
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      } else if (q.offset && sqlite())
        put(" LIMIT -1");
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
      }
    } else if (oracle() || mssql() || db2() || firebird()) {
      if (q.offset) {
        put(" OFFSET ");
        expr(q, q.offset);
        put(" ROWS");
      }
      if (q.limit && (oracle() || db2() || firebird() || q.offset)) {
        put((db2() || firebird()) && !q.offset ? " FETCH FIRST " : " FETCH NEXT ");
        expr(q, q.limit);
        put(q.limitUnit == RowLimitUnit::Percent ? " PERCENT ROWS ONLY" : " ROWS ONLY");
      }
    }
  }

void Printer::insert(const ModelStatement &q) {
    if (q.ext().firebirdUpsert && (!firebird() || program.sourceDialect != dialect ||
        q.insertSource != InsertSource::Values || q.rows.size() != 1 || !q.conflicts.empty() ||
        q.replaceExisting || q.ext().cockroachUpsert))
      fail("UPDATE OR INSERT requires Firebird matching and write semantics");
    if (q.replaceExisting && ((!mysql() && !dameng()) || !q.conflicts.empty()))
      fail("REPLACE requires native delete/insert and unique-key semantics");
    if (q.ext().cockroachUpsert && (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachUpsert) ||
        program.sourceExtension != targetExtension || q.replaceExisting || !q.conflicts.empty() ||
        q.identityOverride != IdentityOverride::None))
      fail("UPSERT requires native CockroachDB primary-key conflict semantics");
    put(q.ext().firebirdUpsert ? "UPDATE OR INSERT " :
        q.ext().cockroachUpsert ? "UPSERT " : q.replaceExisting ? "REPLACE " : "INSERT ");
    if (q.ext().mySqlDelayed) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect)
        fail("DELAYED requires its original MySQL insert semantics");
      put("DELAYED ");
    }
    for (const auto &modifier : q.modifiers) {
      static constexpr std::array<std::string_view, 8> allowed{{"HIGH_PRIORITY","IGNORE","LOW_PRIORITY","OR ABORT","OR FAIL","OR IGNORE","OR REPLACE","OR ROLLBACK"}};
      static_assert(quesail::sql::compiler::isSortedWords(allowed));
      if (!quesail::sql::compiler::containsSortedWord(allowed, modifier))
        fail("unsupported INSERT modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    put("INTO ");
    target(q);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &col) { identifier(col); });
      put(")");
    }
    if (mssql())
      returning(q);
    identityOverride(q.identityOverride, q.insertSource == InsertSource::DefaultValues);
    switch (q.insertSource) {
    case InsertSource::Values:
      writeValues(q);
      break;
    case InsertSource::Query:
      put(" ");
      statement(q.source);
      break;
    case InsertSource::DefaultValues:
      put(" DEFAULT VALUES");
      break;
    case InsertSource::Assignments:
      put(" SET ");
      assignments(q, q.assignments);
      break;
    default:
      fail("INSERT source missing", DiagnosticCode::InvalidQueryShape);
    }
    if (q.ext().firebirdUpsert) {
      if (!q.ext().firebirdUpsert->matching.empty()) {
        put(" MATCHING (");
        separated(q.ext().firebirdUpsert->matching, [&](const auto &column) { identifier(column); });
        put(")");
      }
      order(q);
      pagination(q);
    }
    if ((!sqlite() && q.conflicts.size() > 1) || (sqlite() && !q.conflicts.empty() &&
        (!dialectPrinterTraits(program.sourceDialect).isSqliteEngine || q.insertSource == InsertSource::DefaultValues)))
      fail("UPSERT branches require their native dialect and a supported INSERT source");
    for (std::size_t i = 0; i < q.conflicts.size(); ++i) {
      tick();
      const auto &arm = q.conflicts[i];
      if (arm.targets.empty() && i + 1 != q.conflicts.size())
        fail("only the final SQLite ON CONFLICT clause may omit its target", DiagnosticCode::InvalidQueryShape);
      conflictArm(q, arm);
    }
    if (!mssql())
      returning(q);
  }

void Printer::conflictArm(const ModelStatement &q, const ModelConflict &conflict) {
    if (!conflict.rowAlias.empty()) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || q.replaceExisting ||
          (q.insertSource != InsertSource::Values && q.insertSource != InsertSource::Assignments))
        fail("incoming row aliases require native MySQL VALUES or SET");
      put(" AS ");
      identifier(conflict.rowAlias);
      if (!conflict.columnAliases.empty()) {
        put("(");
        separated(conflict.columnAliases, [&](const auto &col) { identifier(col); });
        put(")");
      }
    }
    if (isDuplicateKeyAction(conflict.action)) {
      const bool openGauss = targetExtension == SqlExtension::OpenGauss && program.sourceExtension == targetExtension;
      if (!mysql() && !openGauss && !(dameng() && program.sourceExtension == targetExtension)) fail("ON DUPLICATE KEY UPDATE requires a compatible native target");
      put(" ON DUPLICATE KEY UPDATE ");
      if (conflict.action == ConflictAction::DuplicateKeyNothing) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE NOTHING requires openGauss");
        put("NOTHING");
      } else assignments(q, conflict.assignments);
      if (conflict.where) {
        if (!openGauss) fail("ON DUPLICATE KEY UPDATE WHERE requires openGauss");
        put(" WHERE ");
        expr(q, conflict.where);
      }
    } else if (conflict.action != ConflictAction::None) {
      if ((!pg() && !sqlite()) || program.sourceDialect != dialect)
        fail("ON CONFLICT requires the same dialect's uniqueness behavior");
      const auto select = conflict.action == ConflictAction::Select;
      if (select && (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresConflictSelect) ||
                     (conflict.targets.empty() && conflict.constraint.empty()) || q.returning.empty() ||
                     !conflict.assignments.empty()))
        fail("ON CONFLICT DO SELECT needs a native PostgreSQL conflict target and RETURNING");
      if (!select && conflict.selectLock)
        fail("conflict row locking requires DO SELECT", DiagnosticCode::InvalidQueryShape);
      put(" ON CONFLICT");
      if (!conflict.targets.empty()) {
        put(" (");
        separated(conflict.targets, [&](const auto &target) {
          if (target.parenthesized) put("(");
          expr(q, target.expression, target.parenthesized ? ExpressionRoot::Delimited : ExpressionRoot::Default);
          if (target.parenthesized) put(")");
          if (!target.collation.empty()) {
            put(" COLLATE ");
            put(collationName(target.collation));
          }
          if (!target.operatorClass.empty()) {
            if (!pg()) fail("operator classes require a native PostgreSQL conflict target");
            put(" ");
            name(target.operatorClass);
            if (!target.operatorClassOptions.empty())
              postgresIndexOptions(target.operatorClassOptions, false);
          }
          if (target.sort == ConflictSort::Ascending) put(" ASC");
          else if (target.sort == ConflictSort::Descending) put(" DESC");
        });
        put(")");
      } else if (!conflict.constraint.empty()) {
        put(" ON CONSTRAINT ");
        identifier(conflict.constraint);
      }
      if (conflict.targetWhere) {
        put(" WHERE ");
        expr(q, conflict.targetWhere);
      }
      if (conflict.action == ConflictAction::Nothing)
        put(" DO NOTHING");
      else {
        if (select) {
          put(" DO SELECT");
          if (conflict.selectLock) {
            put(" FOR ");
            put(rowLockStrengthName(*conflict.selectLock));
          }
        } else {
          put(" DO UPDATE SET ");
          assignments(q, conflict.assignments);
        }
        if (conflict.where) {
          put(" WHERE ");
          expr(q, conflict.where);
        }
      }
    }
  }

void Printer::update(const ModelStatement &q) {
    put("UPDATE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "HIGH_PRIORITY" && modifier != "IGNORE" &&
          modifier.rfind("OR ", 0) != 0)
        fail("unsupported UPDATE modifier");
      put(modifier);
      put(" ");
    }
    top(q);
    if (mysql())
      relation(q, q.sourceFrom);
    else
      target(q, !mssql());
    db2BusinessPortion(q, q.ext().db2BusinessPortion);
    put(" SET ");
    assignments(q, q.assignments);
    if (mssql())
      returning(q);
    if (!mysql() && q.sourceFrom) {
      put(" FROM ");
      relation(q, q.sourceFrom);
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }

void Printer::deleteStatement(const ModelStatement &q) {
    const auto &deletionTarget=q.targetReference?q.targetReference:q.target;
    if (dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::MariaDb) &&
        q.deleteTargets.empty() && deletionTarget && !deletionTarget->alias.empty())
      fail("MariaDB single-table DELETE aliases require a version-aware source");
    if (!mysql() && !q.modifiers.empty()) fail("DELETE modifiers require a MySQL-family target");
    put("DELETE ");
    for (const auto &modifier : q.modifiers) {
      if (modifier != "LOW_PRIORITY" && modifier != "HIGH_PRIORITY" && modifier != "QUICK" &&
          modifier != "IGNORE")
        fail("unsupported DELETE modifier");
    }
    const std::vector<std::string_view> modifierOrder=dialectPrinterTraits(dialect).isOceanBaseEngine?
        std::vector<std::string_view>{"IGNORE","LOW_PRIORITY","QUICK"}:
        std::vector<std::string_view>{"LOW_PRIORITY","HIGH_PRIORITY","QUICK","IGNORE"};
    for (const auto modifier:modifierOrder)
      if (std::find(q.modifiers.begin(),q.modifiers.end(),modifier)!=q.modifiers.end()) {
        put(modifier);
        put(" ");
      }
    top(q);
    if (mysql() && !q.deleteTargets.empty()) {
      separated(q.deleteTargets, [&](const auto &n) { name(n); });
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else if (mssql() && q.sourceFrom) {
      target(q, false);
      returning(q);
      put(" FROM ");
      relation(q, q.sourceFrom);
    } else {
      put("FROM ");
      target(q);
      db2BusinessPortion(q, q.ext().db2BusinessPortion);
      if (mssql())
        returning(q);
      if (q.sourceFrom) {
        put(oracle() ? " FROM " : " USING ");
        relation(q, q.sourceFrom);
      }
    }
    where(q);
    exasolSkyline(q);
    if (firebird()) {
      order(q);
      pagination(q);
    } else if (mysql()) {
      order(q);
      if (q.limit) {
        put(" LIMIT ");
        expr(q, q.limit);
      }
    }
    if (!mssql())
      returning(q);
  }

void Printer::h2KeyedMerge(const ModelStatement &q) {
    put("MERGE INTO ");
    target(q, false);
    if (!q.columns.empty()) {
      put(" (");
      separated(q.columns, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (!q.ext().h2MergeKeys->empty()) {
      put(" KEY (");
      separated(*q.ext().h2MergeKeys, [&](const auto &column) { identifier(column); });
      put(")");
    }
    if (q.insertSource == InsertSource::Values)
      writeValues(q);
    else if (q.insertSource == InsertSource::Query) {
      put(" ");
      statement(q.source);
    } else {
      fail("H2 MERGE requires VALUES or a source query", DiagnosticCode::InvalidQueryShape);
    }
  }

void Printer::sqlServerStatisticsOptions(const std::vector<SqlServerStatisticsOption> &options) {
    if (options.empty()) return;
    put(" WITH ");
    separated(options, [&](const auto &option) {
      put(sqlServerStatisticsOptionName(option.kind));
      if (const auto *sample = std::get_if<SqlServerStatisticsSample>(&option.value)) {
        put(" " + std::to_string(sample->size));
        put(sample->percent ? " PERCENT" : " ROWS");
      } else if (const auto *partitions = std::get_if<SqlServerStatisticsPartitions>(&option.value)) {
        put(" ON PARTITIONS (");
        separated(*partitions, [&](const auto &partition) {
          put(std::to_string(partition.first));
          if (partition.second) put(" TO " + std::to_string(*partition.second));
        });
        put(")");
      } else if (const auto *value = std::get_if<bool>(&option.value)) {
        put(*value ? " = ON" : " = OFF");
      } else if (const auto *value = std::get_if<std::uint64_t>(&option.value)) {
        put(" = " + std::to_string(*value));
      }
    });
  }

void Printer::oracleErrorLogging(const ModelStatement &q) {
    if (!q.ext().oracleErrorLogging) return;
    const auto &log = *q.ext().oracleErrorLogging;
    if (!oracle() || targetExtension != SqlExtension::None || program.sourceDialect != dialect ||
        program.sourceExtension != targetExtension)
      fail("LOG ERRORS requires native Oracle error logging semantics");
    if (log.table.size() > 2 || (log.rejectLimit && log.unlimited) || (log.tag && log.tag >= q.expressions.size()))
      fail("invalid Oracle LOG ERRORS model", DiagnosticCode::InvalidQueryShape);
    put(" LOG ERRORS");
    if (!log.table.empty()) {
      put(" INTO ");
      name(log.table);
    }
    if (log.tag) {
      put(" (");
      expr(q, log.tag, ExpressionRoot::Delimited);
      put(")");
    }
    if (log.unlimited) put(" REJECT LIMIT UNLIMITED");
    else if (log.rejectLimit) put(" REJECT LIMIT " + std::to_string(*log.rejectLimit));
  }

void Printer::merge(const ModelStatement &q) {
    if ((dialectPrinterTraits(dialect).isDerbyEngine || dialectPrinterTraits(program.sourceDialect).isDerbyEngine) && dialect != program.sourceDialect)
      fail("Derby MERGE requires native branch binding and generated column semantics");
    if ((db2() || dialectPrinterTraits(program.sourceDialect).isDb2Engine) && dialect != program.sourceDialect)
      fail("Db2 MERGE requires native row matching and update semantics");
    if (q.ext().db2MergeElseIgnore && !db2())
      fail("ELSE IGNORE is specific to Db2 LUW MERGE");
    if ((h2() || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::H2)) && dialect != program.sourceDialect)
      fail("H2 MERGE requires native row matching and update semantics");
    if (q.ext().h2MergeKeys) {
      if (!h2()) fail("KEY-based MERGE requires H2");
      h2KeyedMerge(q);
      return;
    }
    const bool oracleReturning = hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OracleMergeReturning) &&
        program.sourceDialect == dialect && program.sourceExtension == targetExtension;
    if ((!mssql() && q.ext().outputInto) || (!mssql() && !pg() && !oracleReturning && !q.returning.empty()) ||
        (!oracleReturning && !q.returningInto.empty()))
      fail("MERGE output clauses are not covered");
    if (mysql() || sqlite())
      fail("MERGE is unavailable in target dialect");
    if (!q.mergeOn || !q.sourceFrom || q.mergeClauses.empty())
      fail("incomplete MERGE model", DiagnosticCode::InvalidQueryShape);
    put("MERGE ");
    top(q);
    put("INTO ");
    target(q);
    put(" USING ");
    relation(q, q.sourceFrom);
    put(" ON ");
    if (oracle())
      put("(");
    expr(q, q.mergeOn);
    if (oracle())
      put(")");
    for (const auto &clause : q.mergeClauses) {
      put(" WHEN ");
      if (clause.match == MergeMatch::Matched)
        put("MATCHED");
      else if (clause.match == MergeMatch::NotMatchedTarget)
        put("NOT MATCHED");
      else {
        if (!mssql() && !(pg() && program.sourceDialect == dialect))
          fail("NOT MATCHED BY SOURCE is unavailable in target baseline");
        put("NOT MATCHED BY SOURCE");
      }
      if (!oracle() && clause.condition) {
        put(" AND ");
        expr(q, clause.condition);
      }
      put(" THEN ");
      if (clause.db2Signal && clause.action != MergeAction::Signal)
        fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
      switch (clause.action) {
      case MergeAction::Update:
        put("UPDATE SET ");
        assignments(q, clause.assignments);
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Delete:
        if (oracle())
          fail("Oracle MERGE DELETE must follow UPDATE");
        put("DELETE");
        db2BusinessPortion(q, clause.db2BusinessPortion);
        break;
      case MergeAction::Nothing:
        if (dialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
          fail("DO NOTHING is PostgreSQL-specific");
        put("DO NOTHING");
        break;
      case MergeAction::Signal:
        if (!db2() || !clause.db2Signal || !validDb2MergeSqlState(clause.db2Signal->sqlState))
          fail("invalid Db2 MERGE SIGNAL action", DiagnosticCode::InvalidQueryShape);
        put("SIGNAL SQLSTATE ");
        literal(clause.db2Signal->sqlState);
        if (clause.db2Signal->message) {
          put(" SET MESSAGE_TEXT = ");
          expr(q, clause.db2Signal->message, ExpressionRoot::Delimited);
        }
        break;
      case MergeAction::Insert:
        put("INSERT");
        if (!clause.columns.empty()) {
          put(" (");
          separated(clause.columns,
                    [&](const auto &column) { identifier(column); });
          put(")");
        }
        identityOverride(clause.identityOverride, clause.defaultValues);
        if (clause.defaultValues) {
          if (oracle() || db2())
            fail("this MERGE dialect requires an explicit VALUES list");
          put(" DEFAULT VALUES");
        } else {
          put(" VALUES (");
          separated(clause.values, [&](auto id) { expr(q, id); });
          put(")");
        }
        break;
      }
      if (oracle() && clause.condition) {
        put(" WHERE ");
        expr(q, clause.condition);
      }
      if (clause.deleteWhere) {
        if (!oracle() || clause.action != MergeAction::Update)
          fail("post-update DELETE predicate is Oracle-specific");
        put(" DELETE WHERE ");
        expr(q, clause.deleteWhere);
      }
    }
    if (q.ext().db2MergeElseIgnore) put(" ELSE IGNORE");
    writeIsolation(q);
    oracleErrorLogging(q);
    if (mssql() || pg() || oracleReturning) returning(q);
  }

auto Printer::dorisCastProjection(const ModelStatement &q) -> bool {
    if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
        q.kind != StatementKind::Select || q.projections.empty() || !q.tables.empty() ||
        q.from || q.source || !q.ctes.empty() || q.selectInto || q.ext().mysqlSelectInto ||
        q.where || q.prewhere || q.having || q.qualify || q.setOperation || q.valuesQuery ||
        q.distinct || q.distinctSelection || q.fixedJoinOrder || !q.modifiers.empty() ||
        !q.groupBy.empty() || !q.groupingSets.empty() || !q.orderBy.empty() ||
        !q.namedWindows.empty() || q.limit || q.offset || !q.rowLocks.empty() ||
        q.ext().mySqlQueryGroup || q.tableQuery != TableQuerySyntax::None)
      return false;
    for (const auto &field : q.projections) {
      tick();
      const auto &root = expression(q, field.expression);
      if (root.kind != ExprKind::Cast && root.kind != ExprKind::Convert) return false;
    }
    for (std::size_t i = 1; i < q.expressions.size(); ++i) {
      tick();
      const auto &e = q.expressions[i];
      if (e.query || e.extraOrEmpty().window || e.distinct || e.extraOrEmpty().withinGroup || e.extraOrEmpty().aggregateInputOrder) return false;
      switch (e.kind) {
      case ExprKind::Number: case ExprKind::Null: case ExprKind::Boolean:
      case ExprKind::String: case ExprKind::Parameter: case ExprKind::ArrayConstructor:
        break;
      case ExprKind::Unary:
        if (e.value != "+" && e.value != "-") return false;
        break;
      case ExprKind::Subscript:
        if (e.value == ".") return false;
        break;
      case ExprKind::Call: {
        if (e.routineResolved || e.name.size() != 1) return false;
        const auto op = builtinOperator(program.sourceProfile(q), e.name, e.nameQuoted, e.argumentCount());
        if (!op || !isDorisGrammar(op->nativeProfile) || !detail::dorisCollectionFunction(op->name) ||
            e.argumentCount() < op->minArguments || e.argumentCount() > op->maxArguments) return false;
        break;
      }
      case ExprKind::Cast: case ExprKind::Convert:
        if (!e.castType || (e.kind == ExprKind::Convert && e.value != "TRY_CAST")) return false;
        if (!e.castType->structured && (e.castType->name.size() != 1 ||
            (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front()) ||
            !detail::dorisSignatureType(asciiUpper(e.castType->name.front())))) return false;
        break;
      default: return false;
      }
    }
    return true;
  }

} // namespace quesail::sql::compiler::printer_detail
