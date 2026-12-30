#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
namespace quesail::sql::compiler::printer_detail {

void Printer::tableName(const ModelTable &table, bool partitionAfterAlias, bool writeTarget) {
    if (table.inheritance != TableInheritance::Default && !pg())
      fail("explicit table inheritance requires PostgreSQL scan semantics");
    if (table.inheritance == TableInheritance::Only)
      put("ONLY ");
    if (table.sqlServerTableVariable) {
      if (!mssql() || dialect != program.sourceDialect || table.name.size() != 1)
        fail("a table variable requires the source Transact-SQL batch semantics");
      parameter(table.name.front());
    } else {
      if (table.informixLocation)
        fail("Informix database and server qualifiers require the original statement");
      const bool omittedSchema = program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::SqlServer) &&
                                 table.name.size() == 3 && table.name[1].empty();
      if (omittedSchema && !mssql())
        fail("SQL Server database..table requires an explicit schema for a different target dialect");
      name(table.name, omittedSchema);
    }
    if (table.oracleDatabaseLink) {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None)
        fail("remote table references require Oracle database link semantics");
      put("@");
      identifier(table.oracleDatabaseLink->name);
    }
    if (writeTarget && table.cockroachHints) cockroachTableHints(*table.cockroachHints);
    if (table.inheritance == TableInheritance::IncludeDescendants)
      put(" *");
    if (!writeTarget && table.cockroachHints) cockroachTableHints(*table.cockroachHints);
    if (!partitionAfterAlias) partitionSelection(table);
  }

void Printer::indexHints(const ModelTable &table) {
    if (!table.indexHints.empty() && dialect != program.sourceDialect)
      fail("table index hints require the original dialect and physical indexes");
    for (const auto &hint : table.indexHints) {
      switch (hint.kind) {
      case IndexHintKind::IndexedBy:
        if (!sqlite() || hint.indexes.size() != 1)
          fail("INDEXED BY requires one SQLite index", DiagnosticCode::InvalidQueryShape);
        put(" INDEXED BY ");
        identifier(hint.indexes.front());
        continue;
      case IndexHintKind::NotIndexed:
        if (!sqlite()) fail("NOT INDEXED requires SQLite");
        put(" NOT INDEXED");
        continue;
      case IndexHintKind::Use: put(" USE INDEX"); break;
      case IndexHintKind::Force: put(" FORCE INDEX"); break;
      case IndexHintKind::Ignore: put(" IGNORE INDEX"); break;
      }
      if (!mysql()) fail("this index hint requires a MySQL-family dialect");
      switch (hint.scope) {
      case IndexHintScope::Default: break;
      case IndexHintScope::Join: put(" FOR JOIN"); break;
      case IndexHintScope::OrderBy: put(" FOR ORDER BY"); break;
      case IndexHintScope::GroupBy: put(" FOR GROUP BY"); break;
      }
      put(" (");
      separated(hint.indexes, [&](const auto &entry) { identifier(entry); });
      put(")");
    }
  }

void Printer::sqlServerTableHints(const ModelTable &table) {
    if (table.sqlServerHints.empty()) return;
    if (!mssql() || program.sourceDialect != dialect)
      fail("SQL Server table hints require native locking and access-path semantics");
    using H = SqlServerTableHintKind;
    const auto index = [&](const auto &entry) {
      if (const auto *number = std::get_if<std::uint32_t>(&entry)) put(std::to_string(*number));
      else identifier(std::get<std::string>(entry));
    };
    put(" WITH (");
    separated(table.sqlServerHints, [&](const auto &hint) {
      put(sqlServerTableHintName(hint.kind));
      if (hint.kind == H::Index) {
        put(" (");
        separated(hint.indexes, index);
        put(")");
      } else if (hint.kind == H::ForceSeek && !hint.indexes.empty()) {
        put(" (");
        index(hint.indexes.front());
        put(" (");
        separated(hint.seekColumns, [&](const auto &name) { identifier(name); });
        put("))");
      } else if (hint.spatialCells) {
        put(" = ");
        put(std::to_string(*hint.spatialCells));
      }
    });
    put(")");
  }

void Printer::table(const ModelStatement &q, std::size_t index) {
    if (index >= q.tables.size())
      fail("invalid table reference", DiagnosticCode::InvalidQueryShape);
    const auto &t = q.tables[index];
    if (t.spannerChangeRead)
      fail("Spanner change streams require their native streaming request");
    if (t.mysqlDual) {
      if (!mysql() || dialect != program.sourceDialect) fail("DUAL requires MySQL event schedule semantics");
      put("DUAL");
      return;
    }
    if (t.pseudo)
      fail("pseudo-table cannot be a FROM source");
    if (const auto &series = t.integerSeries) {
      if ((!pg() && !mssql()) || program.sourceDialect != dialect || t.alias.empty() ||
          !t.definition || t.definition->columns.size() != 1 ||
          (series->bits != 32 && series->bits != 64) || series->step == 0)
        fail("invalid portable integer series", DiagnosticCode::InvalidQueryShape);
      const auto &output = t.definition->columns.front().name;
      const bool wrapped = mssql() && output != "value";
      if (wrapped) {
        put("(SELECT [value] AS ");
        identifier(output);
        put(" FROM ");
      }
      put(pg() ? "pg_catalog.generate_series(" : "GENERATE_SERIES(");
      const auto bound = [&](const auto &value) {
        if (series->bits == 32 && value && (*value < std::numeric_limits<std::int32_t>::min() ||
                                           *value > std::numeric_limits<std::int32_t>::max()))
          fail("integer series argument exceeds its type", DiagnosticCode::InvalidQueryShape);
        put("CAST(");
        put(value ? std::to_string(*value) : "NULL");
        put(series->bits == 64 ? " AS BIGINT)" : " AS INT)");
      };
      bound(series->start);
      put(", ");
      bound(series->stop);
      put(", ");
      bound(series->step);
      put(wrapped ? ")) AS " : ") AS ");
      identifier(t.alias);
      if (pg()) {
        put("(");
        identifier(output);
        put(")");
      }
      return;
    }
    if (t.pivot && pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres)) {
      postgresPivot(q,t);
      return;
    }
    if (t.unpivot && pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres)) {
      postgresUnpivot(q,t);
      return;
    }
    if (t.clickHouseMerge)
      fail("ClickHouse merge requires native table selection");
    if (t.derbyTableFunction)
      fail("Derby table functions require the original statement");
    if (t.firebirdProcedure) {
      if (!firebird() || !dialectPrinterTraits(program.sourceDialect).isFirebirdEngine)
        fail("Firebird selectable procedures require native row-source semantics");
      name(t.name);
      if (!t.firebirdProcedure->arguments.empty()) {
        put("(");
        separated(t.firebirdProcedure->arguments, [&](auto id) { expr(q, id, ExpressionRoot::Delimited); });
        put(")");
      }
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
      }
      return;
    }
    if (t.trinoUnnest) {
      const auto &unnest = t.trinoUnnest->syntax;
      const auto &elementTypes = t.trinoUnnest->postgresElementTypes;
      const bool postgresZip = !elementTypes.empty() && pg() &&
          program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && usesCoreSqlGrammar(targetExtension);
      const bool nativeUnnest = elementTypes.empty() && trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino);
      if (!nativeUnnest && !postgresZip)
        fail("Trino UNNEST requires native row-source semantics");
      if (unnest.arguments.empty() || (t.alias.empty() && !t.columnAliases.empty()))
        fail("invalid Trino UNNEST row source", DiagnosticCode::InvalidQueryShape);
      if (postgresZip) {
        if (elementTypes.size() != unnest.arguments.size() || t.alias.empty() ||
            t.columnAliases.size() != unnest.arguments.size() + std::size_t(unnest.withOrdinality))
          fail("the PostgreSQL UNNEST mapping requires explicit output names", DiagnosticCode::InvalidQueryShape);
        const bool zip = unnest.arguments.size() > 1;
        if (zip) put("ROWS FROM (");
        for (std::size_t i = 0; i < unnest.arguments.size(); ++i) {
          if (i) put(", ");
          const auto argument = unnest.arguments[i];
          const auto &element = elementTypes[i];
          if (element != "BOOLEAN" && element != "SMALLINT" && element != "INTEGER" && element != "BIGINT" &&
              element != "BYTEA")
            fail("invalid PostgreSQL UNNEST array element type", DiagnosticCode::InvalidQueryShape);
          put("pg_catalog.unnest(");
          const bool cast = expression(q, argument).kind == ExprKind::ArrayConstructor;
          if (cast) put("CAST(");
          expr(q, argument, ExpressionRoot::Delimited);
          if (cast) { put(" AS "); put(element == "BYTEA" ? "pg_catalog.bytea" : element); put("[])"); }
          put(")");
        }
        if (zip) put(")");
      } else {
        put("UNNEST(");
        separated(unnest.arguments, [&](auto argument) { expr(q, argument, ExpressionRoot::Delimited); });
        put(")");
      }
      if (unnest.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.snowflakeFlatten)
      fail("Snowflake FLATTEN SQL generation requires native row-source support");
    if (t.h2RowFunction) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect)
        fail("H2 row functions require native row-source semantics");
      const auto &function = *t.h2RowFunction;
      if (function.rangeSchema) {
        identifier(*function.rangeSchema);
        put(".");
      }
      put(h2RowFunctionName(function.kind));
      put("(");
      if (h2TypedTable(function.kind)) {
        if (function.columns.empty() || function.columns.size() != function.arguments.size() ||
            function.withOrdinality || function.rangeSchema)
          fail("invalid H2 typed table declaration", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < function.columns.size(); ++i) {
          if (i) put(", ");
          const auto &column = function.columns[i];
          identifier(column.name);
          put(" ");
          type(*column.type);
          put(" = ");
          expr(q, function.arguments[i]);
        }
      } else {
        separated(function.arguments, [&](const auto &argument) { expr(q, argument); });
      }
      put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      if (!t.alias.empty()) {
        put(" AS ");
        identifier(t.alias);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.oracleRowSource) {
      const auto &row = t.oracleRowSource->syntax;
      if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension)
        fail("Oracle row sources need native table function and collection semantics");
      const bool wrapper = row.form == OracleRowSource::Form::Collection;
      if (wrapper) put("TABLE(");
      const auto &input = q.expressions.at(row.value);
      if (wrapper && input.kind == ExprKind::Subquery) expressionQuery(input.query);
      else expr(q, row.value);
      if (wrapper) put(")");
      if (!t.alias.empty()) {
        put(" ");
        identifier(t.alias);
      }
      return;
    }
    if (t.postgresTableFunction) {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres))
        fail("PostgreSQL functions in FROM require native row-source semantics");
      const auto &function = *t.postgresTableFunction;
      if (function.members.empty() || (!function.rowsFrom && function.members.size() != 1))
        fail("invalid PostgreSQL function members", DiagnosticCode::InvalidQueryShape);
      const auto columns = [&](const auto &items) {
        put("(");
        separated(items, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
        });
        put(")");
      };
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (function.rowsFrom) put("ROWS FROM(");
      separated(function.members, [&](const auto &member) {
        expr(q, member.call);
        if (function.rowsFrom && !member.columns.empty()) {
          put(" AS ");
          columns(member.columns);
        }
      });
      if (function.rowsFrom) put(")");
      if (function.withOrdinality) put(" WITH ORDINALITY");
      const auto &typed = function.members.front().columns;
      if (!t.inferredFunctionAlias || (!function.rowsFrom && !typed.empty()) || !t.columnAliases.empty()) {
        put(" AS ");
        if (!t.inferredFunctionAlias) identifier(t.alias);
        if (!function.rowsFrom && !typed.empty()) columns(typed);
        if (!t.columnAliases.empty()) {
          put("(");
          separated(t.columnAliases, [&](const auto &column) { identifier(column); });
          put(")");
        }
      }
      return;
    }
    if (t.postgresFunction!=PostgresRowFunction::None) {
      if (t.sourceLateralKeyword) put("LATERAL ");
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || !t.query || t.alias.empty())
        fail("set-returning function requires compatible PostgreSQL semantics");
      const auto &rows=query(t.query);
      if (rows.projections.size()!=1 || rows.projections.front().alias.empty())
        fail("set-returning function has an incomplete output shape",DiagnosticCode::InvalidQueryShape);
      const auto &projection=rows.projections.front();
      expr(rows,projection.expression);
      if (t.ordinalityColumn) put(" WITH ORDINALITY");
      const auto defaultAlias=t.postgresFunction==PostgresRowFunction::Unnest?"unnest":"generate_series";
      const bool omitAlias=t.sourceFunctionColumnAliases && t.inferredFunctionAlias && t.alias==defaultAlias;
      const auto effectiveColumn=omitAlias?std::string(defaultAlias):t.alias;
      auto aliases=t.sourceFunctionColumnAliases.value_or(t.ordinalityColumn?2:1);
      if((!aliases && projection.alias!=effectiveColumn) || (t.ordinalityColumn && *t.ordinalityColumn!="ordinality" && aliases<2))
        aliases=t.ordinalityColumn?2:1;
      if(aliases>2 || (aliases==2 && !t.ordinalityColumn))
        fail("invalid PostgreSQL function column alias count",DiagnosticCode::InvalidQueryShape);
      if(!omitAlias || aliases) {
        put(" AS ");identifier(t.alias);
      }
      if(aliases) {
        put("(");identifier(projection.alias);
        if (aliases==2) {put(", ");identifier(*t.ordinalityColumn);}
        put(")");
      }
      return;
    }
    if (t.sqlServerFunction) {
      if (!mssql() || program.sourceDialect != dialect)
        fail("SQL Server table-valued functions require native row-source semantics");
      const auto &function = *t.sqlServerFunction;
      const auto builtin = sqlServerRowFunctionName(function.kind);
      if (function.kind != SqlServerRowFunction::XmlNodes && !builtin.empty() && !t.columnAliases.empty())
        fail("built-in SQL Server table functions do not accept output column alias lists");
      if (function.kind == SqlServerRowFunction::XmlNodes) {
        if (!function.xmlReceiver || t.alias.empty() || t.columnAliases.size() != 1 ||
            function.arguments.size() != 1 || q.expressions.at(function.arguments.front()).kind != ExprKind::String)
          fail("invalid SQL Server XML nodes row source", DiagnosticCode::InvalidQueryShape);
        expr(q, function.xmlReceiver);
        put(".nodes");
      } else if (builtin.empty()) name(t.name);
      else put(builtin);
      put("(");
      if (const auto &fts = function.fullText) {
        using Target = SqlServerFullTextTarget;
        const auto property = fts->target.target == Target::Property;
        const auto list = fts->target.target == Target::Columns;
        const auto all = fts->target.target == Target::AllColumns;
        if (!sqlServerRankedFullText(function.kind) || fts->relation.empty() || fts->relation.size() > 4 ||
            fts->relation.back().empty() || (fts->relation.size() == 4 && !fts->relation.front().empty()) ||
            function.arguments.size() != 1u + std::size_t(fts->language) + std::size_t(fts->limit) ||
            (all ? !fts->columns.empty() : list ? fts->columns.empty() : fts->columns.size() != 1) ||
            property != fts->target.property.has_value())
          fail("invalid SQL Server ranked full-text row source", DiagnosticCode::InvalidQueryShape);
        for (std::size_t i = 0; i < fts->relation.size(); ++i) {
          if (i) put(".");
          if (!fts->relation[i].empty()) identifier(fts->relation[i]);
        }
        put(", ");
        if (all) {
          put("*");
        } else if (property) {
          put("PROPERTY(");
          identifier(fts->columns.front().name);
          put(", ");
          literal(fts->target.property->name, fts->target.property->unicodeString);
          put(")");
        } else {
          if (list) put("(");
          separated(fts->columns, [&](const auto &column) { identifier(column.name); });
          if (list) put(")");
        }
        put(", ");
        expr(q, function.arguments.front());
        if (fts->language) {
          put(", LANGUAGE ");
          expr(q, function.arguments.at(1));
        }
        if (fts->limit) {
          put(", ");
          expr(q, function.arguments.back());
        }
      } else {
        separated(function.arguments, [&](const auto id) { expr(q, id); });
      }
      put(")");
      if (!function.columns.empty()) {
        put(" WITH (");
        separated(function.columns, [&](const auto &column) {
          identifier(column.name);
          put(" ");
          type(column.type);
          if (column.path) {
            if (q.expressions.at(column.path).kind != ExprKind::String)
              fail("OPENJSON output path must be a string literal", DiagnosticCode::InvalidQueryShape);
            put(" ");
            expr(q, column.path);
          }
          if (column.asJson) put(" AS JSON");
        });
        put(")");
      }
    } else if (t.postgresJsonTable) {
      if (!pg() || program.sourceDialect != dialect)
        fail("PostgreSQL JSON_TABLE requires native path evaluation and row expansion");
      const auto &json = *t.postgresJsonTable;
      if (t.sourceLateralKeyword) put("LATERAL ");
      put("JSON_TABLE(");
      expr(q, json.document);
      postgresJsonFormat(json.format);
      put(", ");
      literal(json.path);
      if (json.pathName) {
        put(" AS ");
        identifier(*json.pathName);
      }
      if (!json.passing.empty()) {
        put(" PASSING ");
        separated(json.passing, [&](const auto &argument) {
          expr(q, argument.value);
          postgresJsonFormat(argument.declaration.format);
          put(" AS ");
          identifier(argument.declaration.name);
        });
      }
      postgresJsonColumns(q, json.columns, 0);
      postgresJsonResponse(q, json.onError, " ON ERROR");
      put(")");
    } else if (t.sqliteJsonWalk) {
      if (!sqlite() || program.sourceDialect != dialect)
        fail("SQLite JSON walkers require the native virtual-table semantics");
      tableName(t);
      if (t.sqliteJsonWalk->explicitCall) {
        put("(");
        separated(t.sqliteJsonWalk->arguments, [&](const auto argument) { expr(q, argument); });
        put(")");
      }
    } else if (t.jsonTable) {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || t.alias.empty())
        fail("JSON_TABLE requires a native MySQL document and relation alias");
      put("JSON_TABLE(");
      expr(q, t.jsonTable->document);
      put(", ");
      literal(t.jsonTable->path);
      jsonTableColumns(t.jsonTable->columns, 0);
      put(")");
    } else if (t.name.empty()) {
      if (t.sourceLateralKeyword && pg()) put("LATERAL ");
      put("(");
      statement(t.query);
      put(")");
    } else
      tableName(t);
    if (t.oracleFlashback) {
      if (!oracle() || program.sourceDialect != dialect)
        fail("Oracle flashback requires native historical row-source semantics");
      const auto &flashback = *t.oracleFlashback;
      const auto unit = [&](OracleFlashbackUnit value) {
        put(value == OracleFlashbackUnit::Scn ? " SCN " : " TIMESTAMP ");
      };
      if (flashback.versions) {
        const auto &range = *flashback.versions;
        put(" VERSIONS BETWEEN");
        unit(range.unit);
        if (range.lower) expr(q, range.lower);
        else put("MINVALUE");
        put(" AND ");
        if (range.upper) expr(q, range.upper);
        else put("MAXVALUE");
      }
      if (flashback.asOf) {
        put(" AS OF");
        unit(flashback.asOf->unit);
        expr(q, flashback.asOf->value);
      }
    }
    if (t.doltRevision)
      fail("Dolt table revisions require the original versioned row source");
    if (t.snowflakeTimeTravel)
      fail("Snowflake Time Travel requires the original historical row source");
    if (t.hsqlDbHistory) {
      if (!dialectPrinterTraits(dialect).isHsqlDbEngine || program.sourceDialect != dialect)
        fail("HyperSQL system-time reads need native history semantics");
      const auto &history = *t.hsqlDbHistory;
      put(" FOR SYSTEM_TIME ");
      switch (history.mode) {
      case HsqlDbHistoricalReadMode::AsOf: put("AS OF "); break;
      case HsqlDbHistoricalReadMode::FromTo: put("FROM "); break;
      case HsqlDbHistoricalReadMode::Between: put("BETWEEN "); break;
      }
      expr(q, history.lower);
      if (history.upper) {
        put(history.mode == HsqlDbHistoricalReadMode::FromTo ? " TO " : " AND ");
        expr(q, history.upper);
      }
    }
    if (t.rowMatch) rowMatch(*t.rowMatch);
    std::string inputAlias=t.alias;
    if (t.pivot) inputAlias=t.pivot->inputAlias.value_or(std::string{});
    if (t.unpivot) inputAlias=t.unpivot->inputAlias.value_or(std::string{});
    if (t.name.empty() && t.query && inputAlias.empty() && !sqlite() && !oracle() && !pg() && !trino())
      fail("target requires an explicit derived table alias");
    if (!inputAlias.empty()) {
      put(oracle() ? " " : " AS ");
      identifier(inputAlias);
    }
    if (t.tiDbSnapshot) {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect)
        fail("TiDB stale reads require the native historical snapshot");
      put(" AS OF TIMESTAMP ");
      expr(q, t.tiDbSnapshot->timestamp);
    }
    indexHints(t);
    sqlServerTableHints(t);
    if (!t.columnAliases.empty()) {
      const bool namedPostgresSource = pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && !t.name.empty();
      if (!allowsDerivedColumnAliases(dialect) || inputAlias.empty() ||
          (!namedPostgresSource && !t.sqlServerFunction && !t.postgresJsonTable && (!t.query || !t.name.empty())))
        fail("target does not support this derived table column alias list");
      if (dialect != program.sourceDialect && !pg() &&
          (!t.definition || !t.definition->arityKnown || t.definition->columns.size() != t.columnAliases.size()))
        fail("target requires one derived alias per column; source has a partial alias list");
      put(" (");
      separated(t.columnAliases, [&](const auto &name) { identifier(name); });
      put(")");
    }
    if (t.sampling) {
      if (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || t.query ||
          t.sampling->milliPercent>TableSampling::full)
        fail("TABLESAMPLE requires native PostgreSQL scan and sampling semantics");
      put(t.sampling->method == TableSamplingMethod::System ? " TABLESAMPLE SYSTEM (" : " TABLESAMPLE BERNOULLI (");
      put(tableSamplePercent(t.sampling->milliPercent));
      put(")");
      if (t.sampling->repeatable) {
        put(" REPEATABLE (");
        put(std::to_string(*t.sampling->repeatable));
        put(")");
      }
    }
    if (t.pivot) pivot(q, *t.pivot);
    if (t.unpivot) unpivot(q,*t.unpivot);
  }

void Printer::rowMatch(const ModelRowMatch &match) {
    if (!oracle() || dialect!=program.sourceDialect ||
        (match.comparison!="=" && match.comparison!="<>" && match.comparison!="<" &&
         match.comparison!=">" && match.comparison!="<=" && match.comparison!=">=") ||
        (!match.nullOrdering.empty() && match.nullOrdering!="FIRST" && match.nullOrdering!="LAST"))
      fail("MATCH_RECOGNIZE requires native Oracle row pattern semantics");
    put(" MATCH_RECOGNIZE (");
    if (match.partition) {
      put("PARTITION BY ");
      identifier(*match.partition);
      put(" ");
    }
    put("ORDER BY ");
    identifier(match.order);
    put(match.descending?" DESC":" ASC");
    if (!match.nullOrdering.empty()) {
      put(" NULLS ");
      put(match.nullOrdering);
    }
    put(" MEASURES COUNT(*) AS ");
    identifier(match.measure);
    put(" ONE ROW PER MATCH AFTER MATCH SKIP PAST LAST ROW PATTERN (");
    identifier(match.variable);
    put("+) DEFINE ");
    identifier(match.variable);
    put(" AS ");
    identifier(match.variable);
    put(".");
    identifier(match.testColumn);
    put(" ");
    put(match.comparison);
    put(" ");
    put(std::to_string(match.threshold));
    put(")");
  }

void Printer::postgresTransformSource(const ModelTable &table,std::string_view alias,std::size_t width) {
    put(" FROM (");
    if (table.name.empty()) statement(table.query);
    else {
      put("SELECT * FROM ");
      tableName(table);
    }
    put(") AS ");
    identifier(std::string(alias));
    put(" (");
    for (std::size_t i=0;i<width;++i) {
      if (i) put(", ");
      identifier("__nvd_col_"+std::to_string(i));
    }
    put(")");
  }

void Printer::postgresPivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.pivot;
    if (table.sampling || !shape.relationAlias || !table.pivotInput || !table.definition ||
        !table.definition->complete || shape.axisOrdinals.empty() || shape.buckets.empty() ||
        table.definition->columns.size()!=shape.groupingOrdinals.size()+shape.buckets.size())
      fail("Calcite PIVOT emission needs resolved columns and an output alias");
    const auto aggregate=asciiUpper(shape.aggregate);
    if (aggregate!="COUNT" && aggregate!="SUM" && aggregate!="MIN" && aggregate!="MAX" && aggregate!="AVG")
      fail("unsupported PostgreSQL PIVOT aggregate");
    if (!shape.argumentOrdinal && aggregate!="COUNT")
      fail("PostgreSQL PIVOT aggregate is missing its input",DiagnosticCode::InvalidQueryShape);
    constexpr auto source="__nvd_pivot_input";
    const auto field=[&](std::size_t ordinal) {
      if (ordinal>=table.pivotInput->columns.size())
        fail("invalid PostgreSQL PIVOT input ordinal",DiagnosticCode::InvalidQueryShape);
      identifier(source);
      put(".");
      identifier("__nvd_col_"+std::to_string(ordinal));
    };
    put("(SELECT ");
    for (std::size_t i=0;i<shape.groupingOrdinals.size();++i) {
      field(shape.groupingOrdinals[i]);
      put(" AS ");
      identifier(table.definition->columns[i].name);
      put(", ");
    }
    for (std::size_t i=0;i<shape.buckets.size();++i) {
      const auto &bucket=shape.buckets[i];
      if (i) put(", ");
      put("pg_catalog.");
      put(aggregate);
      put("(");
      if (shape.argumentOrdinal) field(*shape.argumentOrdinal);
      else put("*");
      put(") FILTER (WHERE ");
      if (bucket.values.size()!=shape.axisOrdinals.size())
        fail("invalid PostgreSQL PIVOT bucket width",DiagnosticCode::InvalidQueryShape);
      for (std::size_t j=0;j<bucket.values.size();++j) {
        if (j) put(" AND ");
        field(shape.axisOrdinals[j]);
        put(" = ");
        expr(query,bucket.values[j]);
      }
      put(") AS ");
      identifier(table.definition->columns[shape.groupingOrdinals.size()+i].name);
    }
    postgresTransformSource(table,source,table.pivotInput->columns.size());
    put(" GROUP BY ");
    if (shape.groupingOrdinals.empty()) put("()");
    else separated(shape.groupingOrdinals,field);
    put(") AS ");
    identifier(*shape.relationAlias);
  }

void Printer::postgresUnpivot(const ModelStatement &query,const ModelTable &table) {
    const auto &shape=*table.unpivot;
    if (!table.query || table.sampling || !shape.relationAlias || !table.unpivotInput ||
        !table.definition || !table.definition->complete || shape.measures.empty() ||
        shape.descriptors.empty() || shape.inputOrdinals.empty() || shape.inputOrdinals.size()!=shape.inputs.size())
      fail("Calcite UNPIVOT emission needs a derived input with resolved columns");
    const std::string source="__nvd_unpivot_input",values="__nvd_unpivot_values";
    const auto sourceColumn=[&](std::size_t ordinal) { return "__nvd_col_"+std::to_string(ordinal); };
    const auto field=[&](const std::string &alias,const std::string &column) {
      identifier(alias);
      put(".");
      identifier(column);
    };
    put("(SELECT ");
    for (auto ordinal:shape.retainedOrdinals) {
      field(source,sourceColumn(ordinal));
      put(" AS ");
      identifier(table.unpivotInput->columns.at(ordinal).name);
      put(", ");
    }
    for (const auto &label:shape.descriptors) {
      field(values,label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { field(values,measure); });
    postgresTransformSource(table,source,table.unpivotInput->columns.size());
    put(" CROSS JOIN LATERAL (VALUES ");
    for (std::size_t i=0;i<shape.inputs.size();++i) {
      const auto &input=shape.inputs[i];
      if (shape.inputOrdinals[i].size()!=shape.measures.size() || input.columns.size()!=shape.measures.size() ||
          (!input.labels.empty() && input.labels.size()!=shape.descriptors.size()))
        fail("invalid Calcite UNPIVOT row mapping",DiagnosticCode::InvalidQueryShape);
      if (i) put(", ");
      put("(");
      const auto defaultLabel=input.labels.empty()?unpivotDefaultLabel(input.columns):std::string{};
      for (std::size_t j=0;j<shape.descriptors.size();++j) {
        put("CAST(");
        if (input.labels.empty()) literal(defaultLabel);
        else expr(query,input.labels[j]);
        put(" AS text), ");
      }
      separated(shape.inputOrdinals[i],[&](auto ordinal) { field(source,sourceColumn(ordinal)); });
      put(")");
    }
    put(") AS ");
    identifier(values);
    put(" (");
    for (const auto &label:shape.descriptors) {
      identifier(label);
      put(", ");
    }
    separated(shape.measures,[&](const auto &measure) { identifier(measure); });
    put(")");
    if (!shape.includeNulls.value_or(false)) {
      put(" WHERE ");
      for (std::size_t i=0;i<shape.measures.size();++i) {
        if (i) put(" OR ");
        field(values,shape.measures[i]);
        put(" IS NOT NULL");
      }
    }
    put(") AS ");
    identifier(*shape.relationAlias);
  }

void Printer::unpivot(const ModelStatement &query,const ModelUnpivot &unpivot) {
    if (dialect!=program.sourceDialect || (!oracle() && !mssql()))
      fail("UNPIVOT requires an explicit target mapping");
    if (unpivot.inputs.empty() || unpivot.measures.empty() || unpivot.descriptors.empty() ||
        (mssql() && (!unpivot.relationAlias || unpivot.includeNulls ||
                     unpivot.measures.size()!=1 || unpivot.descriptors.size()!=1)))
      fail("invalid UNPIVOT model",DiagnosticCode::InvalidQueryShape);
    const auto names=[&](const std::vector<std::string> &columns) {
      if (columns.size()>1) put("(");
      separated(columns,[&](const auto &column) { identifier(column); });
      if (columns.size()>1) put(")");
    };
    put(" UNPIVOT");
    if (unpivot.includeNulls)
      put(*unpivot.includeNulls?" INCLUDE NULLS":" EXCLUDE NULLS");
    put(" (");
    names(unpivot.measures);
    put(" FOR ");
    names(unpivot.descriptors);
    put(" IN (");
    separated(unpivot.inputs,[&](const auto &input) {
      if (input.columns.size()!=unpivot.measures.size()) fail("invalid UNPIVOT input tuple");
      names(input.columns);
      if (!input.labels.empty()) {
        if (!oracle() || input.labels.size()!=unpivot.descriptors.size()) fail("invalid UNPIVOT label tuple");
        put(" AS ");
        if (input.labels.size()>1) put("(");
        separated(input.labels,[&](auto label) { expr(query,label); });
        if (input.labels.size()>1) put(")");
      }
    });
    put("))");
    if (unpivot.relationAlias) {
      put(oracle()?" ":" AS ");
      identifier(*unpivot.relationAlias);
    }
  }

void Printer::pivot(const ModelStatement &q, const ModelPivot &pivot) {
    if (dialect != program.sourceDialect || (!oracle() && !mssql()))
      fail("PIVOT requires proven target grouping and output column semantics");
    const auto &fn = pivot.aggregate;
    if ((fn != "SUM" && fn != "AVG" && fn != "MIN" && fn != "MAX" && fn != "COUNT" &&
         !(mssql() && fn == "COUNT_BIG")) || pivot.axes.size()!=1 || pivot.buckets.empty() ||
        (pivot.argument.empty() && !(oracle() && fn == "COUNT")) ||
        (mssql() && (!pivot.relationAlias || pivot.aggregateAlias)))
      fail("invalid PIVOT model", DiagnosticCode::InvalidQueryShape);
    put(" PIVOT (");
    put(fn);
    put("(");
    if (pivot.argument.empty()) put("*");
    else name(pivot.argument);
    put(")");
    if (pivot.aggregateAlias) { put(" AS "); identifier(*pivot.aggregateAlias); }
    put(" FOR ");
    identifier(pivot.axes.front());
    put(" IN (");
    separated(pivot.buckets, [&](const auto &bucket) {
      if (mssql()) {
        if (!bucket.name || !bucket.values.empty()) fail("invalid SQL Server PIVOT output column");
        identifier(*bucket.name);
      } else {
        if (bucket.values.size()!=1) fail("Oracle PIVOT needs a static IN value");
        expr(q,bucket.values.front());
        if (bucket.name) { put(" AS "); identifier(*bucket.name); }
      }
    });
    put("))");
    if (pivot.relationAlias) {
      put(oracle() ? " " : " AS ");
      identifier(*pivot.relationAlias);
    }
  }

void Printer::postgresJsonResponse(const ModelStatement &q, const PostgresJsonBehavior &behavior, const char *event) {
    using Response = PostgresJsonResponse;
    switch (behavior.response) {
    case Response::Unspecified: return;
    case Response::Null: put(" NULL"); break;
    case Response::Error: put(" ERROR"); break;
    case Response::Default: put(" DEFAULT "); expr(q, behavior.fallback); break;
    case Response::True: put(" TRUE"); break;
    case Response::False: put(" FALSE"); break;
    case Response::Unknown: put(" UNKNOWN"); break;
    case Response::EmptyArray: put(" EMPTY ARRAY"); break;
    case Response::EmptyObject: put(" EMPTY OBJECT"); break;
    }
    put(event);
  }

void Printer::postgresJsonColumns(const ModelStatement &q,
      const std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> &columns,
      std::size_t depth) {
    using Kind = JsonTableColumnKind;
    using Wrapper = PostgresJsonWrapper;
    if (columns.empty()) fail("JSON_TABLE requires at least one column", DiagnosticCode::InvalidQueryShape);
    if (depth >= 128)
      fail("JSON_TABLE column nesting exceeds output limit", DiagnosticCode::ResourceLimit);
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      if (column.kind == Kind::Nested) {
        if (!column.path) fail("NESTED PATH requires a path literal", DiagnosticCode::InvalidQueryShape);
        put("NESTED PATH ");
        literal(*column.path);
        if (column.pathName) {
          put(" AS ");
          identifier(*column.pathName);
        }
        postgresJsonColumns(q, column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE column lacks a name", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == Kind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      if (column.kind == Kind::Exists) put(" EXISTS");
      postgresJsonFormat(column.format);
      if (column.path) {
        put(" PATH ");
        literal(*column.path);
      }
      switch (column.wrapper) {
      case Wrapper::Default: break;
      case Wrapper::Without: put(" WITHOUT WRAPPER"); break;
      case Wrapper::Conditional: put(" WITH CONDITIONAL WRAPPER"); break;
      case Wrapper::Unconditional: put(" WITH UNCONDITIONAL WRAPPER"); break;
      }
      if (column.quotes == PostgresJsonQuotes::Keep) put(" KEEP QUOTES");
      if (column.quotes == PostgresJsonQuotes::Omit) put(" OMIT QUOTES");
      postgresJsonResponse(q, column.onEmpty, " ON EMPTY");
      postgresJsonResponse(q, column.onError, " ON ERROR");
    });
    put(")");
  }

void Printer::jsonTableColumns(const std::vector<BasicJsonTableColumn<std::string,std::vector<std::string>>> &columns,
                        std::size_t depth) {
    if (columns.empty() || depth >= options.maxNesting)
      fail("invalid or over-budget JSON_TABLE column structure", DiagnosticCode::ResourceLimit);
    auto response = [&](const JsonTableResponse &behavior, const char *event) {
      switch (behavior.kind) {
      case JsonTableResponseKind::Unspecified: return;
      case JsonTableResponseKind::Null: put(" NULL"); break;
      case JsonTableResponseKind::Error: put(" ERROR"); break;
      case JsonTableResponseKind::Default: put(" DEFAULT "); literal(behavior.json); break;
      }
      put(event);
    };
    put(" COLUMNS (");
    separated(columns, [&](const auto &column) {
      tick();
      if (column.kind == JsonTableColumnKind::Nested) {
        put("NESTED PATH ");
        literal(column.path);
        jsonTableColumns(column.children, depth + 1);
        return;
      }
      if (!column.name) fail("JSON_TABLE output column name is missing", DiagnosticCode::InvalidQueryShape);
      identifier(*column.name);
      if (column.kind == JsonTableColumnKind::Ordinality) {
        put(" FOR ORDINALITY");
        return;
      }
      put(" ");
      type(column.type);
      put(column.kind == JsonTableColumnKind::Exists ? " EXISTS PATH " : " PATH ");
      literal(column.path);
      response(column.onEmpty, " ON EMPTY");
      response(column.onError, " ON ERROR");
    });
    put(")");
  }

void Printer::relation(const ModelStatement &q, RelationId root) {
    struct Action {
      RelationId relation = 0;
      ExprId expression = 0;
      std::string text;
      bool allowComma = true;
    };
    std::vector<Action> work{{root, 0, {}}};
    auto text = [&](std::string t) { work.push_back({0, 0, std::move(t)}); };
    while (!work.empty()) {
      tick();
      auto a = std::move(work.back());
      work.pop_back();
      if (a.expression) {
        expr(q, a.expression, ExpressionRoot::Delimited);
        continue;
      }
      if (!a.relation) {
        put(a.text);
        continue;
      }
      if (a.relation > q.relations.size())
        fail("invalid relation reference", DiagnosticCode::InvalidQueryShape);
      const auto &r = q.relations[a.relation - 1];
      if (!r.left) {
        table(q, r.table);
        continue;
      }
      if (!r.right)
        fail("join missing right operand", DiagnosticCode::InvalidQueryShape);
      const bool nativeTrino = trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino);
      const bool nativeComma = r.comma && (nativeTrino || (pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres)));
      const bool sqliteSource = dialectPrinterTraits(program.sourceDialect).isSqliteEngine;
      const bool sqliteComma = sqlite() && sqliteSource && r.comma;
      if (sqliteSource && !sqlite() && ((r.comma && (r.condition || !r.usingColumns.empty())) ||
          (!r.natural && r.join != JoinKind::Cross && !r.condition && r.usingColumns.empty())))
        fail("SQLite join precedence or omitted condition requires a target rewrite");
      if(nativeComma) {
        if(!a.allowComma || r.join!=JoinKind::Cross || r.condition || r.natural || !r.usingColumns.empty())
          fail("comma source list cannot be used as a joined-table operand",DiagnosticCode::InvalidQueryShape);
        work.push_back({r.right,0,{}});text(", ");work.push_back({r.left,0,{}});
        continue;
      }
      const bool sourceInner=pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) &&
          r.sourceJoinKind==JoinKind::Inner && r.join==JoinKind::Cross && r.lateral &&
          !r.implicitLateral && !r.condition && !r.natural && r.usingColumns.empty();
      std::string join;
      if (r.fixedOrder && sqlite() && sqliteSource && r.join == JoinKind::Cross) {
        join = "CROSS JOIN";
      } else if (r.fixedOrder) {
        if (!mysql() || (r.lateral && !r.implicitLateral) || r.join != JoinKind::Inner || r.natural)
          fail("fixed join order requires a native STRAIGHT_JOIN");
        join = "STRAIGHT_JOIN";
      } else if (r.lateral && !r.implicitLateral && !nativeTrino) {
        const bool postgresPredicate = pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres);
        if ((!mssql() && !oracle() && !pg()) ||
            (r.join != JoinKind::Cross && r.join != JoinKind::Left &&
             !(postgresPredicate && r.join == JoinKind::Inner)) ||
            (!postgresPredicate && (r.condition || r.natural || !r.usingColumns.empty())))
          fail("invalid lateral relation");
        if (pg()) {
          const bool keyword=program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || r.sourceLateralKeyword.value_or(true);
          join = r.join == JoinKind::Left ? "LEFT JOIN" :
                 sourceInner || r.join == JoinKind::Inner ? "INNER JOIN" : "CROSS JOIN";
          if(keyword) join+=" LATERAL";
        }
        else join = r.join == JoinKind::Left ? "OUTER APPLY" : "CROSS APPLY";
      } else switch (r.join) {
      case JoinKind::Inner:
        if (mysql() && dialectPrinterTraits(program.sourceDialect).isMySqlFamilyEngine && r.sourceJoinKind == JoinKind::Cross)
          join = "CROSS JOIN";
        else join = r.natural && dialectPrinterTraits(dialect).isTiDbEngine ? "JOIN" : "INNER JOIN";
        break;
      case JoinKind::Left:
        join = "LEFT JOIN";
        break;
      case JoinKind::Right:
        join = "RIGHT JOIN";
        break;
      case JoinKind::Full:
        join = "FULL JOIN";
        break;
      case JoinKind::Cross:
        join = "CROSS JOIN";
        break;
      default:
        fail("invalid JOIN kind", DiagnosticCode::InvalidQueryShape);
      }
      if (pg() && !r.lateral && r.sourceLateralKeyword.value_or(false)) join += " LATERAL";
      put("(");
      text(")");
      if (pg() && r.lateral && !r.condition && !r.natural && r.usingColumns.empty() &&
          (r.join == JoinKind::Left || sourceInner)) {
        text(" ON TRUE");
      } else if (r.condition) {
        work.push_back({0, r.condition, {}});
        text(" ON ");
      } else if (!r.usingColumns.empty()) {

        text(")");
        for (std::size_t i = r.usingColumns.size(); i > 0; --i) {
          text(quotedIdentifier(r.usingColumns[i - 1]));
          if (i > 1)
            text(", ");
        }
        text(" USING (");
      }
      work.push_back({r.right, 0, {},false});
      text(sqliteComma ? ", " : " " + std::string(r.natural ? "NATURAL " : "") + join + " ");
      work.push_back({r.left, 0, {},false});
    }
  }

void Printer::projections(const ModelStatement &q,
                   const std::vector<ModelProjection> &projections) {
    if (projections.empty())
      fail("empty projection list", DiagnosticCode::InvalidQueryShape);
    separated(projections, [&](const auto &p) {
      if (!p.trinoWildcardAliases.empty() || expression(q, p.expression).kind == ExprKind::TrinoRowWildcard)
        fail("Trino ROW wildcard expansion requires native output shape semantics");
      if (!p.excludedColumns.empty())
        fail("wildcard exclusions require a verified target-specific rewrite");
      if (!p.replacements.empty() || !p.renames.empty())
        fail("wildcard replacements or renames require a verified target-specific rewrite");
      if (p.sqlServerAssignment) sqlServerAssignmentHead(*p.sqlServerAssignment);
      expr(q, p.expression, ExpressionRoot::Delimited);
      bool nativeDefault=false;
      if(pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) && p.implicitAlias) {
        auto field=p.expression;
        while(expression(q,field).kind==ExprKind::Subscript && !expression(q,field).operands.empty()) {
          tick();field=expression(q,field).operands.front();
        }
        const auto &base=expression(q,field);
        nativeDefault=(base.kind==ExprKind::ArrayConstructor && p.alias=="array") ||
            (field!=p.expression && base.kind==ExprKind::Name && !base.name.empty() && p.alias==base.name.back()) ||
            (field==p.expression && base.kind==ExprKind::Call && !base.name.empty() &&
             base.name.back()=="generate_series" && p.alias==base.name.back());
      }
      if (!p.alias.empty() && !nativeDefault) {
        put(" AS ");
        identifier(p.alias);
      }
    });
  }

void Printer::assignments(const ModelStatement &q,
                   const std::vector<Assignment> &assignments) {
    if (assignments.empty())
      fail("empty SET assignments", DiagnosticCode::InvalidQueryShape);
    separated(assignments, [&](const auto &a) {
      if (a.targets.empty() && !a.sqlServerVariable)
        fail("assignment has no target", DiagnosticCode::InvalidQueryShape);
      if ((a.sqlServerVariable || a.sqlServerOperation != SqlServerScalarOperator::Assign) &&
          (!mssql() || dialect != program.sourceDialect))
        fail("compound or variable column assignments require native SQL Server semantics");
      if (a.sqlServerOperation == SqlServerScalarOperator::XmlModify) {
        if (a.sqlServerVariable || a.targets.size() != 1 || expression(q,a.value).kind != ExprKind::String)
          fail("XML modify requires one column and an XML DML literal", DiagnosticCode::InvalidQueryShape);
        expr(q, a.targets.front());
        put(".modify(");
        expr(q, a.value, ExpressionRoot::Delimited);
        put(")");
        return;
      }
      if (a.sqlServerVariable) {
        expr(q, a.sqlServerVariable);
        if (!a.targets.empty()) put(" = ");
      }
      if (a.targets.size() > 1)
        put("(");
      separated(a.targets, [&](auto id) { expr(q, id); });
      if (a.targets.size() > 1)
        put(")");
      const auto operation = sqlServerScalarOperatorName(a.sqlServerOperation);
      if (operation.empty()) fail("unrecognized assignment operator");
      put(" " + std::string(operation) + " ");
      expr(q, a.value, ExpressionRoot::Delimited);
    });
  }

void Printer::order(const ModelStatement &q) {
    if (q.orderBy.empty())
      return;
    put(q.hierarchy && q.hierarchy->orderSiblingsRange.end ? " ORDER SIBLINGS BY " : " ORDER BY ");
    separated(q.orderBy, [&](const auto &o) {
      expr(q, o.expression, ExpressionRoot::Delimited);
      if (o.descending)
        put(" DESC");
      else if (o.explicitAscending && (pg() || db2()) && program.sourceDialect == dialect)
        put(" ASC");
      if (!o.nulls.empty()) {
        if (o.nulls != "FIRST" && o.nulls != "LAST")
          fail("invalid NULL ordering");
        put(" NULLS ");
        put(o.nulls);
      }
    });
  }

void Printer::where(const ModelStatement &q) {
    if (q.ext().currentOf) {
      const auto &cursor = *q.ext().currentOf;
      if (q.where || program.sourceDialect != dialect || (!pg() && !oracle() && !mssql() && !firebird()) ||
          (cursor.kind != CursorReferenceKind::Named && !mssql()))
        fail("positioned writes require the source cursor semantics");
      put(" WHERE CURRENT OF ");
      if (cursor.kind == CursorReferenceKind::Global) put("GLOBAL ");
      const auto local = cursor.localSymbol;
      if (local && (local >= options.localNames.size() || options.localNames[local].positional))
        fail("positioned write requires its named procedure cursor");
      if (cursor.kind == CursorReferenceKind::Variable)
        parameter(local ? "@" + options.localNames[local].name : cursor.name);
      else
        identifier(local ? options.localNames[local].name : cursor.name);
    } else if (q.where) {
      put(" WHERE ");
      expr(q, q.where, ExpressionRoot::Delimited);
    }
  }

void Printer::exasolSkyline(const ModelStatement &q) {
    if (!q.ext().exasolSkyline) return;
    if (!dialectPrinterTraits(dialect).isExasolEngine || !dialectPrinterTraits(program.sourceDialect).isExasolEngine ||
        (q.kind != StatementKind::Select && q.kind != StatementKind::Update && q.kind != StatementKind::Delete))
      fail("PREFERRING requires the native Exasol Skyline semantics");
    const auto &skyline = *q.ext().exasolSkyline;
    using Kind = ExasolPreferenceKind;
    enum class Token { Term, Close, Plus, PriorTo };
    std::vector<std::pair<Token, std::size_t>> pending{{Token::Term, skyline.root}};
    put(" PREFERRING ");
    while (!pending.empty()) {
      tick();
      const auto [token, index] = pending.back();
      pending.pop_back();
      if (token == Token::Close) { put(")"); continue; }
      if (token == Token::Plus) { put(" PLUS "); continue; }
      if (token == Token::PriorTo) { put(" PRIOR TO "); continue; }
      if (!index || index > skyline.terms.size()) fail("invalid Exasol preference term", DiagnosticCode::InvalidQueryShape);
      const auto &term = skyline.terms[index - 1];
      if (term.left >= index || term.right >= index) fail("cyclic Exasol preference term", DiagnosticCode::InvalidQueryShape);
      switch (term.kind) {
      case Kind::Group:
      case Kind::Inverse: {
        const bool unwrap = term.kind == Kind::Group && term.left && term.left <= skyline.terms.size() &&
            skyline.terms[term.left - 1].kind == Kind::Predicate;
        if (!unwrap) { put(term.kind == Kind::Inverse ? "INVERSE(" : "("); pending.emplace_back(Token::Close, 0); }
        pending.emplace_back(Token::Term, term.left);
        break;
      }
      case Kind::Plus:
      case Kind::PriorTo:
        pending.emplace_back(Token::Term, term.right);
        pending.emplace_back(term.kind == Kind::Plus ? Token::Plus : Token::PriorTo, 0);
        pending.emplace_back(Token::Term, term.left);
        break;
      case Kind::High:
      case Kind::Low:
      case Kind::Predicate:
        if (term.kind == Kind::High) put("HIGH ");
        else if (term.kind == Kind::Low) put("LOW ");
        expr(q, term.expression, ExpressionRoot::Delimited);
        break;
      }
    }
    if (!skyline.partitionBy.empty()) {
      put(" PARTITION BY ");
      separated(skyline.partitionBy, [&](auto key) { expr(q, key, ExpressionRoot::Delimited); });
    }
  }


} // namespace quesail::sql::compiler::printer_detail
