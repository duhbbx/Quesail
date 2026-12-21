#include "compiler_test_common.hpp"

void phase3ParserRecoveryAndMultiDiagnostics() {
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT a +, b FROM users u WHERE x = GROUP BY y HAVING z = ORDER BY");
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() >= 3);
    CHECK(c->statements.empty());
    CHECK(c->recoveredStatements.size() == 1);
    const auto &recovered = c->recoveredStatements.front();
    CHECK(recovered.recovered);
    CHECK(recovered.tables.size() == 1);
    CHECK(c->ast.identifier(recovered.tables.front().name.front().identifier) == "users");
    bool hasErrorNode = false;
    for (ExprId id = 1; id <= c->ast.size(); ++id) {
      if (c->ast.expression(id).kind == ExprKind::Error) {
        hasErrorNode = true;
        break;
      }
    }
    CHECK(hasErrorNode);
    CHECK(dumpAST(*c).find("\"kind\":\"error\"") != std::string::npos);
  }
  {
    const auto c = compile(Dialect::PostgreSQL, "SELECT 1 + FROM users u");
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() == 1);
    CHECK(c->recoveredStatements.size() == 1);
    CHECK(c->recoveredStatements.front().recovered);
    CHECK(c->recoveredStatements.front().tables.size() == 1);
  }
  {
    const auto c = compile(Dialect::PostgreSQL, "SELECT COALESCE(a +, b) FROM users u");
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() == 1);
    CHECK(c->recoveredStatements.size() == 1);
    CHECK(c->recoveredStatements.front().tables.size() == 1);
    bool hasErrorInsideCall = false;
    for (ExprId id = 1; id <= c->ast.size(); ++id) {
      const auto &e = c->ast.expression(id);
      if (e.kind == ExprKind::Call && e.operands.size() == 2 &&
          c->ast.expression(e.operands.front()).kind == ExprKind::Error)
        hasErrorInsideCall = true;
    }
    CHECK(hasErrorInsideCall);
  }
  {
    const auto c = compile(Dialect::PostgreSQL, "SELECT * FROM (SELECT a + FROM users u) sub WHERE x = 1");
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() == 1);
    CHECK(c->recoveredStatements.size() == 1);
    CHECK(c->recoveredStatements.front().where != 0);
    bool foundInnerTable = false;
    for (QueryId qid = 1; qid <= c->ast.queryCount(); ++qid) {
      const auto &q = c->ast.query(qid);
      if (!q.tables.empty() && !q.tables.front().name.empty() &&
          c->ast.identifier(q.tables.front().name.front().identifier) == "users")
        foundInnerTable = true;
    }
    CHECK(foundInnerTable);
  }
  {
    LanguageOptions opts;
    opts.limits.diagnostics = 2;
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT a +, b FROM users u WHERE x = GROUP BY y HAVING z = ORDER BY",
        opts);
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() <= 2);
  }
  // Phase 15A: Fine-grained JOIN / FROM / ORDER BY / GROUP BY / UPDATE SET / empty projection recovery
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT u.id FROM users u JOIN orders o ON o.user_id = JOIN items i ON i.order_id = o.id WHERE u.active = true");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.tables.size() == 3);
    CHECK(rec.where != 0);
  }
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT u.id FROM users u LEFT JOIN orders o WHERE u.id = 1");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.tables.size() == 2);
    CHECK(rec.where != 0);
  }
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT a, b FROM users ORDER BY a +, b DESC");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.orderBy.size() == 2);
    CHECK(c->ast.expression(rec.orderBy[0].expression).kind == ExprKind::Error);
    CHECK(c->ast.expression(rec.orderBy[1].expression).kind == ExprKind::Name);
  }
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT a, b FROM users GROUP BY a +, b");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.groupBy.size() == 2);
    CHECK(c->ast.expression(rec.groupBy[0]).kind == ExprKind::Error);
    CHECK(c->ast.expression(rec.groupBy[1]).kind == ExprKind::Name);
  }
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "UPDATE users SET a = , b = 2 WHERE id = 1");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.assignments.size() == 2);
    CHECK(rec.where != 0);
  }
  {
    const auto c = compile(
        Dialect::PostgreSQL,
        "SELECT a, , b FROM users");
    CHECK(!c->syntaxValid && c->recoveredStatements.size() == 1);
    const auto &rec = c->recoveredStatements.front();
    CHECK(rec.projections.size() == 3);
    CHECK(c->ast.expression(rec.projections[1].expression).kind == ExprKind::Error);
    CHECK(rec.tables.size() == 1);
  }
  // Phase 15B: expectedTokensAtCursor & IncrementalCompileCache probe bypass
  {
    const std::string qClause = "SELECT a FROM users ";
    const auto expClause = expectedTokensAtCursor(Dialect::PostgreSQL, qClause, qClause.size());
    CHECK(expClause.containsKeyword("WHERE"));
    CHECK(expClause.containsKeyword("JOIN"));
    CHECK(expClause.containsKeyword("ORDER"));
    CHECK(expClause.containsKeyword("GROUP"));
    CHECK(expClause.containsKeyword("LIMIT"));

    const std::string qWhere = "SELECT a FROM users WHERE ";
    const auto expWhere = expectedTokensAtCursor(Dialect::PostgreSQL, qWhere, qWhere.size());
    CHECK(expWhere.expectsExpression && expWhere.expectsIdentifier);

    const std::string qSelect = "SELECT ";
    const auto expSelect = expectedTokensAtCursor(Dialect::PostgreSQL, qSelect, qSelect.size());
    CHECK(expSelect.expectsExpression && expSelect.expectsIdentifier);
    CHECK(expSelect.containsKeyword("DISTINCT"));

    IncrementalCompileCache cache(16, 1024 * 1024);
    LanguageOptions probeOpts;
    probeOpts.expectedTokensCursor = qClause.size();
    auto probed = cache.compileStatement(Dialect::PostgreSQL, qClause, probeOpts);
    CHECK(probed && cache.stats().entries == 0);
  }
  // Phase 15C: TriviaIndex lightweight comment anchors
  {
    const std::string sql =
        "/* header comment */\n\n"
        "SELECT a /* inner */ FROM users; -- trailing select comment\n"
        "-- trailing eof comment\n";
    const auto c = compile(Dialect::PostgreSQL, sql);
    CHECK(c->ok() && c->statements.size() == 1);
    const auto trivia = buildTriviaIndex(*c);
    CHECK(!trivia.empty() && trivia.commentCount() == 4);
    const auto &stmt = c->statements.front();
    const auto attached = trivia.triviaFor(stmt.range);
    CHECK(attached.leading.size() == 1 && attached.leading.front().blockComment);
    CHECK(attached.leading.front().blankLinesBefore == 0);
    CHECK(attached.trailing.size() == 1 && attached.trailing.front().trailingOnSameLine);
    CHECK(trivia.innerComments(stmt.range).size() == 1);
    CHECK(trivia.eofComments().size() == 1);
  }
}

void phase17DialectExtRegistryAndMixins() {
  static_assert(sizeof(ModelExpression) <= 320);
  static_assert(sizeof(ModelStatement) <= 4096);
  static_assert(sizeof(Statement) <= 4096);

  // 1. DialectExtSlot & DialectExtBag Copy-on-Write + API
  {
    DialectExtBag bag;
    CHECK(bag.empty() && bag.size() == 0);
    auto &placed = bag.emplace<Phase17CustomPayload>(Phase17CustomPayload{"initial", 7});
    CHECK(placed.label == "initial" && placed.weight == 7);
    CHECK(bag.has<Phase17CustomPayload>() && bag.size() == 1);
    CHECK(!bag.hasOwnerOutside(Dialect::PostgreSQL));
    CHECK(bag.hasOwnerOutside(Dialect::MySQL));
    CHECK(bag.keys() == std::vector<std::string_view>{"test.phase17.custom"});

    DialectExtBag copied = bag;
    CHECK(copied.get<Phase17CustomPayload>()->label == "initial");
    // CoW isolation: mutating copied bag must not affect original bag
    copied.ensure<Phase17CustomPayload>().label = "mutated";
    CHECK(bag.get<Phase17CustomPayload>()->label == "initial");
    CHECK(copied.get<Phase17CustomPayload>()->label == "mutated");

    CHECK(copied.erase<Phase17CustomPayload>());
    CHECK(copied.empty() && !copied.erase<Phase17CustomPayload>());

    ModelExpression expr;
    CHECK(!expr.hasExt<Phase17CustomPayload>());
    expr.setExt(Phase17CustomPayload{"expr-tag", 42});
    CHECK(expr.hasExt<Phase17CustomPayload>());
    CHECK(expr.getExt<Phase17CustomPayload>()->weight == 42);
    CHECK(expr.eraseExt<Phase17CustomPayload>() && !expr.hasExt<Phase17CustomPayload>());

    Statement stmt;
    stmt.setExt(Phase17CustomPayload{"stmt-tag", 9});
    CHECK(stmt.hasExt<Phase17CustomPayload>() && stmt.ext<Phase17CustomPayload>()->weight == 9);
    ModelStatement modelStmt;
    modelStmt.ensureExt<Phase17CustomPayload>().label = "model-tag";
    CHECK(modelStmt.ext<Phase17CustomPayload>()->label == "model-tag");
  }

  // 2. End-to-end AST/Model/JSON verification of the 5 migrated cold statement payloads
  {
    LanguageOptions synapseOpts;
    synapseOpts.extension = SqlExtension::SynapseDedicated;
    const auto syn = compile(
        Dialect::SQLServer,
        "ALTER DATABASE SCOPED CONFIGURATION SET DW_COMPATIBILITY_LEVEL = 50;",
        synapseOpts);
    success(*syn);
    CHECK(syn->statements.front().ext<SynapseCompatibility>() &&
          syn->statements.front().ext<SynapseCompatibility>()->level == 50);
    CHECK(syn->model.front().ext<SynapseCompatibility>() &&
          syn->model.front().ext<SynapseCompatibility>()->level == 50);
    CHECK(dumpAST(*syn).find("\"synapseCompatibility\":{\"level\":50") != std::string::npos);
    CHECK(dumpModel(*syn).find("\"synapseCompatibility\":{\"level\":50") != std::string::npos);

    const auto ntz = compile(Dialect::Netezza, "GROOM TABLE t;");
    success(*ntz);
    CHECK((ntz->statements.front().hasExt<BasicNetezzaMaintenance<QualifiedName, NamePart>>()));
    CHECK((ntz->model.front().hasExt<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>()));
    CHECK(dumpAST(*ntz).find("\"netezzaMaintenance\":{") != std::string::npos);
    CHECK(dumpModel(*ntz).find("\"netezzaMaintenance\":{") != std::string::npos);

    LanguageOptions athenaOpts;
    athenaOpts.extension = SqlExtension::Athena;
    const auto ath = compile(
        Dialect::Trino,
        "UNLOAD (SELECT 1 AS a) TO 's3://bucket/out/' WITH (format = 'PARQUET');",
        athenaOpts);
    success(*ath);
    CHECK(ath->statements.front().ext<BasicAthenaUnload<NamePart>>() &&
          ath->statements.front().ext<BasicAthenaUnload<NamePart>>()->destination == "s3://bucket/out/");
    CHECK(ath->model.front().ext<BasicAthenaUnload<std::string>>() &&
          ath->model.front().ext<BasicAthenaUnload<std::string>>()->destination == "s3://bucket/out/");
    CHECK(dumpAST(*ath).find("\"athenaUnload\":{") != std::string::npos);
    CHECK(dumpModel(*ath).find("\"athenaUnload\":{") != std::string::npos);

    LanguageOptions fabricOpts;
    fabricOpts.extension = SqlExtension::FabricWarehouse;
    const auto fab = compile(
        Dialect::SQLServer,
        "COPY INTO dbo.t FROM 'https://acct.blob.core.windows.net/c/f.csv' WITH (FILE_TYPE = 'CSV');",
        fabricOpts);
    success(*fab);
    CHECK((fab->statements.front().hasExt<BasicFabricCopy<NamePart>>()));
    CHECK((fab->model.front().hasExt<BasicFabricCopy<std::string>>()));
    CHECK(dumpAST(*fab).find("\"fabricCopy\":{\"format\":\"csv\"") != std::string::npos);
    CHECK(dumpModel(*fab).find("\"fabricCopy\":{\"format\":\"csv\"") != std::string::npos);

    const auto pinot = compile(Dialect::Pinot, "SELECT 1 FROM t OPTION(timeoutMs = 100);");
    success(*pinot);
    CHECK(pinot->statements.front().ext<PinotQueryOptions>() &&
          !pinot->statements.front().ext<PinotQueryOptions>()->empty());
    CHECK(pinot->model.front().ext<PinotQueryOptions>() &&
          !pinot->model.front().ext<PinotQueryOptions>()->empty());
    CHECK(dumpAST(*pinot).find("\"pinotOptions\":[") != std::string::npos);
    CHECK(dumpModel(*pinot).find("\"pinotOptions\":[") != std::string::npos);
  }

  // 3. DialectRegistry descriptors, families, and runtime extension hooks
  {
    CHECK(dialectFamily(Dialect::PostgreSQL) == DialectFamily::Postgres);
    CHECK(dialectFamily(Dialect::MySQL) == DialectFamily::MySql);
    CHECK(dialectFamily(Dialect::MariaDB) == DialectFamily::MySql);
    CHECK(dialectFamily(Dialect::TiDB) == DialectFamily::MySql);
    CHECK(dialectFamily(Dialect::OceanBase) == DialectFamily::MySql);
    CHECK(dialectFamily(Dialect::Oracle) == DialectFamily::Oracle);
    CHECK(dialectFamily(Dialect::SQLServer) == DialectFamily::SqlServer);
    CHECK(dialectFamily(Dialect::SQLite) == DialectFamily::Sqlite);

    const auto pgDesc = dialectDescriptor(Dialect::PostgreSQL);
    CHECK(pgDesc.canonicalName == "postgresql" && pgDesc.quoteStyle == IdentifierQuoteStyle::DoubleQuote &&
          pgDesc.defaultSchema == "public" && pgDesc.supportsReturning && pgDesc.supportsOnConflict);

    const auto myDesc = dialectDescriptor(Dialect::MySQL);
    CHECK(myDesc.canonicalName == "mysql" && myDesc.quoteStyle == IdentifierQuoteStyle::Backtick &&
          myDesc.supportsOnDuplicateKey && !myDesc.supportsOnConflict);

    const auto msDesc = dialectDescriptor(Dialect::SQLServer);
    CHECK(msDesc.quoteStyle == IdentifierQuoteStyle::Bracket && msDesc.defaultSchema == "dbo");

    const auto crDesc = dialectDescriptor({Dialect::PostgreSQL, SqlExtension::CockroachDb});
    CHECK(crDesc.family == DialectFamily::Postgres && crDesc.supportsOnConflict);

    auto &reg = DialectRegistry::instance();
    reg.registerExtensionDescriptor("Phase17Demo", pgDesc);
    const auto foundDesc = reg.findExtensionDescriptor("phase17demo");
    CHECK(foundDesc && foundDesc->family == DialectFamily::Postgres);

    reg.registerExtPayloadDumper("test.phase17.custom", [](const DialectExtSlot &slot, std::ostream &out) {
      if (const auto *p = slot.as<Phase17CustomPayload>())
        out << "{\"label\":\"" << p->label << "\",\"weight\":" << p->weight << "}";
    });
    const auto customSlot = DialectExtSlot::make<Phase17CustomPayload>(Phase17CustomPayload{"ok", 11});
    std::ostringstream dumped;
    CHECK(reg.dumpRegisteredExtSlot(customSlot, dumped));
    CHECK(dumped.str() == "{\"label\":\"ok\",\"weight\":11}");
  }

  // 4. PG/MySQL family mixins across all 12 refactored parser classes
  {
    auto compileProfile = [&](Dialect d, SqlExtension ext, const char *sql) {
      LanguageOptions opts;
      opts.extension = ext;
      success(*compile(d, sql, opts));
    };
    compileProfile(Dialect::PostgreSQL, SqlExtension::Hologres, "SELECT 1;");
    compileProfile(Dialect::PostgreSQL, SqlExtension::OpenTenBase, "SELECT 1;");
    compileProfile(Dialect::PostgreSQL, SqlExtension::IvorySql, "SELECT 1;");
    compileProfile(Dialect::PostgreSQL, SqlExtension::Doltgres, "SELECT 1 FROM t AS OF 'main';");
    compileProfile(Dialect::PostgreSQL, SqlExtension::AlloyDb, "SELECT 1;");
    compileProfile(Dialect::PostgreSQL, SqlExtension::RisingWave, "CREATE MATERIALIZED VIEW mv AS SELECT 1;");

    compileProfile(Dialect::MySQL, SqlExtension::HighGoMySql, "USE app;");
    compileProfile(Dialect::MySQL, SqlExtension::TdSql, "CREATE TABLE t (id INT);");
    compileProfile(Dialect::MySQL, SqlExtension::GoldenDb, "SELECT 1;");
    compileProfile(Dialect::MySQL, SqlExtension::MySqlNdb, "SELECT 1;");
    compileProfile(Dialect::MySQL, SqlExtension::SingleStore, "CREATE ROWSTORE TABLE t (id INT);");
    compileProfile(Dialect::MySQL, SqlExtension::PolarDbX, "CREATE TABLE t (id INT) DBPARTITION BY HASH(id);");
  }
}

void malformedInputs() {
  // Deterministic malformed editor input: recovery, progress and bounded
  // output.
  std::mt19937 random(19);
  const std::vector<std::string> pieces = {
      "a",        "1",           " ",         "(",          ")",
      ",",        ";",           "+",         "-",          "*",
      "=",        "'",           "\"",        "NOT ",       "IN ",
      "BETWEEN ", "AND ",        "SELECT ",   "FROM ",      "WHERE ",
      "LIMIT ",   "::",          "$",         "/*",         "*/",
      "\n",       "INSERT ",     "VALUES ",   "UPDATE ",    "DELETE ",
      "SET ",     "JOIN ",       "USING ",    "RETURNING ", "CREATE ",
      "ALTER ",   "DROP ",       "TABLE ",    "DEFAULT ",   "CONSTRAINT ",
      "CHECK ",   "REFERENCES ", "TRUNCATE ", "RENAME "};
  for (int i = 0; i < 2000; ++i) {
    std::string sql = std::vector<std::string>{
        "SELECT ",         "INSERT INTO t ",
        "UPDATE t SET ",   "DELETE FROM t ",
        "WITH q AS(",      "CREATE TABLE t(",
        "ALTER TABLE t ",  "DROP TABLE ",
        "TRUNCATE TABLE ", "CREATE INDEX ix ON t("}[i % 10];
    for (int j = 0, count = int(random() % 60); j < count; ++j)
      sql += pieces[random() % pieces.size()];
    auto c = compile(static_cast<Dialect>(i % 7), sql);
    CHECK(c->ast.size() + c->ast.queryCount() <= c->options.limits.nodes);
    CHECK(c->diagnostics.size() <= c->options.limits.diagnostics);
    if (!c->syntaxValid)
      CHECK(c->model.empty());
    for (const auto &diagnostic : c->diagnostics)
      CHECK(diagnostic.range.end <= sql.size());
  }
}

void setOperationsAndOutputScopes() {
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer,Dialect::SQLite}) {
    const auto from=dialect==Dialect::Oracle?" FROM dual":"";
    auto source=std::string("SELECT 1 AS id")+from+" UNION ALL SELECT 2"+from+" INTERSECT SELECT 2"+from+" ORDER BY id";
    auto c=compile(dialect,source);success(*c);CHECK(c->model.front().setOperation.has_value());
    const auto root=c->model.front().setOperation->kind;
    CHECK(root==((dialect==Dialect::Oracle||dialect==Dialect::SQLite)?SetKind::Intersect:SetKind::Union));
    auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));CHECK(dumpModel(*c).find("setOperation")!=std::string::npos);
    const auto difference=dialect==Dialect::Oracle?" MINUS ":" EXCEPT ";
    c=compile(dialect,std::string("SELECT 1 AS id")+from+difference+"SELECT 2"+from);success(*c);
    CHECK(!compile(dialect,std::string("SELECT 1 AS id,2 AS x")+from+" UNION SELECT 2"+from)->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY missing")->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY 2")->ok());
    CHECK(!compile(dialect,std::string("SELECT 1 AS id")+from+" UNION SELECT 2"+from+" ORDER BY t.id")->ok());
    if(dialect!=Dialect::SQLite) {
      c=compile(dialect,std::string("(SELECT 1 AS id")+from+" UNION SELECT 2"+from+") INTERSECT SELECT 2"+from);success(*c);
      generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    }
  }
  for(auto dialect:{Dialect::PostgreSQL,Dialect::MySQL}) {
    auto c=compile(dialect,"WITH q AS(SELECT 1 AS id) SELECT id FROM q UNION ALL SELECT id+1 FROM q ORDER BY id LIMIT 2;");success(*c);auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    success(*compile(dialect,"SELECT id FROM (SELECT 1 AS id UNION SELECT 2) u ORDER BY id"));
    success(*compile(dialect,"INSERT INTO t(id) SELECT 1 UNION ALL SELECT 2;"));
    success(*compile(dialect,"SELECT (SELECT 1 UNION SELECT 2 LIMIT 1);"));
    success(*compile(dialect,"SELECT 1 INTERSECT ALL SELECT 1;"));
  }
  for(auto dialect:{Dialect::SQLServer,Dialect::SQLite})CHECK(!compile(dialect,"SELECT 1 INTERSECT ALL SELECT 1;")->ok());
  Limits limits;LanguageOptions options;options.limits.nesting=8;std::string chain="SELECT 1";for(int i=0;i<30;++i)chain+=" UNION SELECT 1";auto bounded=compile(Dialect::PostgreSQL,chain,options);CHECK(!bounded->ok());CHECK(has(*bounded,DiagnosticCode::ResourceLimit));
}

void duplicateAssignmentsRespectDialectRules() {
  for(auto d:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer})
    CHECK(!compile(d,"UPDATE t SET x=1,x=2;")->ok());
  success(*compile(Dialect::MySQL,"UPDATE t SET x=1,x=2;"));
  success(*compile(Dialect::SQLite,"UPDATE t SET x=1,x=2;"));
  CHECK(!compile(Dialect::PostgreSQL,"UPDATE t SET (x,x)=(1,2);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"INSERT INTO t(x) VALUES(1) ON CONFLICT(x) DO UPDATE SET x=2,x=3;")->ok());
}

void nullSafeAndPatternPredicates() {
  for(auto sql:{"SELECT NULL IS DISTINCT FROM NULL;","SELECT x IS NOT DISTINCT FROM y FROM t;",
                "SELECT x FROM t WHERE x NOT ILIKE 'a%' OR y IS DISTINCT FROM NULL;",
                "SELECT (1=1)=TRUE,('x' NOT ILIKE 'X')=FALSE,(NULL IS DISTINCT FROM NULL)=FALSE;"}) {
    auto c=compile(Dialect::PostgreSQL,sql);success(*c);auto emitted=generateSql(c->model,Dialect::PostgreSQL);CHECK(emitted.ok());success(*compile(Dialect::PostgreSQL,emitted.sql));
    auto formatted=formatSql(Dialect::PostgreSQL,sql);CHECK(formatted.ok() && formatted.syntaxSupported);
  }
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT (1=1)=TRUE;");success(*c);auto emitted=generateSql(c->model,d);CHECK(emitted.ok());auto roundtrip=compile(d,emitted.sql);success(*roundtrip);
    const auto &q=roundtrip->model.front();const auto &root=q.expressions.at(q.projections[0].expression);CHECK(root.kind==ExprKind::Binary && q.expressions.at(root.operands[0]).kind==ExprKind::Binary);
  }
  CHECK(!compile(Dialect::MySQL,"SELECT x IS DISTINCT FROM y FROM t;")->ok());
  for (auto dialect : {Dialect::PostgreSQL,Dialect::MySQL}) {
    auto sql="SELECT (1=1) is not false, NULL is unknown, TRUE is not unknown;";
    const auto checked=compile(dialect,sql);
    success(*checked);
    CHECK(projection(*checked).kind==ExprKind::TruthTest);
    CHECK(checked->model.types.get(projection(*checked).sqlType).nullability==Nullability::NotNull);
    const auto emitted=generateSql(checked->model,dialect);
    CHECK(emitted.ok());success(*compile(dialect,emitted.sql));
    const auto formatted=formatSql(dialect,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("IS UNKNOWN")!=std::string::npos);
  }
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 2 IS TRUE;")->ok());
  success(*compile(Dialect::MySQL,"SELECT 2 IS TRUE;"));
  const auto symmetric=compile(Dialect::PostgreSQL,
      "SELECT 2 BETWEEN SYMMETRIC 3 AND 1, 0 NOT BETWEEN ASYMMETRIC 1 AND 3;");
  success(*symmetric);
  CHECK(projection(*symmetric).value=="BETWEEN SYMMETRIC");
  const auto generatedBetween=generateSql(symmetric->model,Dialect::PostgreSQL);
  CHECK(generatedBetween.ok());success(*compile(Dialect::PostgreSQL,generatedBetween.sql));
  const auto sqlite = Dialect::SQLite;
  for (const auto *sql : {"SELECT 2 IS TRUE, 0 IS NOT FALSE, 1==1;",
                          "SELECT 1 IS NOT DISTINCT FROM NULL, 1 IS NULL < 2;",
                          "SELECT a IS NOT /* kept */ DISTINCT FROM b FROM t;"}) {
    const auto compiled = compile(sqlite, sql);
    success(*compiled);
    const auto generated = generateSql(compiled->model, sqlite);
    CHECK(generated.ok());
    success(*compile(sqlite, generated.sql));
    const auto formatted = formatSql(sqlite, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatted.sql.find("DISTINCT\nFROM") == std::string::npos);
  }
  const auto renamed = compile(sqlite, "WITH t(true) AS (VALUES (7)) SELECT TRUE, t.column1 FROM t;");
  success(*renamed);
  CHECK(projection(*renamed).kind == ExprKind::Boolean && projection(*renamed,1).binding);
  MemoryCatalog sqliteCatalog;
  sqliteCatalog.tables.push_back({"", "", "flags", {{"TRUE", ValueType::Integer}}});
  const auto shadowed = compile(sqlite, "SELECT TRUE FROM flags;", {}, &sqliteCatalog);
  success(*shadowed);
  CHECK(projection(*shadowed).kind == ExprKind::Name && projection(*shadowed).binding);
  const auto uncertain = compile(sqlite, "SELECT FALSE FROM unknown_table;");
  success(*uncertain);
  CHECK(projection(*uncertain).extraOrEmpty().unresolvedBooleanName);
}

void positionalAndDistinctOrderScopes() {
  for(auto call:{"pg_catalog.sum(n)","\"pg_catalog\".\"sum\"(n)","pg_catalog.count(*)"}) {
    auto c=compile(Dialect::PostgreSQL,std::string("SELECT ")+call+" FROM t;");success(*c);
    auto features=inspectQueryFeatures(c->model.front(),Dialect::PostgreSQL);CHECK(features && features->aggregate);
    CHECK(!compile(Dialect::PostgreSQL,std::string("SELECT id,")+call+" FROM t;")->ok());
  }
  for(auto call:{"other.sum(n)","\"PG_CATALOG\".sum(n)","pg_catalog.\"SUM\"(n)"}) {
    auto c=compile(Dialect::PostgreSQL,std::string("SELECT ")+call+" FROM t;");success(*c);
    auto features=inspectQueryFeatures(c->model.front(),Dialect::PostgreSQL);CHECK(features && !features->aggregate);
  }
  for(auto bad:{"SELECT id,n FROM t ORDER BY 0;","SELECT id,n FROM t ORDER BY 3;",
      "SELECT id,n FROM t ORDER BY -1;","SELECT COUNT(*) FROM t GROUP BY -1;",
      "SELECT id FROM t ORDER BY 1.0;","SELECT COUNT(*) FROM t GROUP BY 'x';",
      "SELECT id FROM t ORDER BY TRUE;","SELECT id FROM t ORDER BY NULL;",
      "SELECT DISTINCT id FROM t ORDER BY n;","SELECT DISTINCT id FROM t ORDER BY id+1;"})
    CHECK(!compile(Dialect::PostgreSQL,bad)->ok());
  for(auto good:{"SELECT id,n FROM t ORDER BY 2;","SELECT DISTINCT id AS n FROM t ORDER BY n;",
      "SELECT DISTINCT id+1 FROM t ORDER BY id+1;","SELECT DISTINCT id+01 FROM t ORDER BY id+1;",
      "SELECT DISTINCT lower(x) FROM t ORDER BY pg_catalog.lower(x);",
      "SELECT DISTINCT id::integer FROM t ORDER BY id::int;",
      "SELECT DISTINCT (SELECT 1) FROM t ORDER BY (SELECT 1);",
      "SELECT DISTINCT id FROM t ORDER BY CAST(id AS INTEGER);",
      "SELECT id FROM t ORDER BY +4;","SELECT COUNT(*) FROM t GROUP BY +1;",
      "SELECT * FROM t ORDER BY 9;","SELECT a.*,a.id FROM(SELECT 1 id,2 n) a GROUP BY 1,2;"})success(*compile(Dialect::PostgreSQL,good));
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT id,n FROM t ORDER BY 2;SELECT id,COUNT(*) FROM t GROUP BY 1;");success(*c);
    const auto &first=c->model.queries.at(c->model.roots[0]-1),&second=c->model.queries.at(c->model.roots[1]-1);
    CHECK(first.expressions.at(first.orderBy[0].expression).outputColumn==1);
    CHECK(second.expressions.at(second.groupBy[0]).outputColumn==0);
    auto emitted=generateSql(c->model,d);CHECK(emitted.ok());success(*compile(d,emitted.sql));
    auto set = compile(d, "SELECT 1 AS a,2 AS b UNION ALL SELECT 3,4 ORDER BY 2;");
    success(*set);
    const auto &result = set->model.front();
    CHECK(result.expressions.at(result.orderBy.front().expression).outputColumn == 1);
  }
  // DML ordering is not a SELECT positional list.
  success(*compile(Dialect::MySQL,"UPDATE t SET n=1 ORDER BY 1 LIMIT 1;"));
}

void groupedColumnSemantics() {
  CHECK(!compile(Dialect::SQLite,"SELECT 1 FROM t HAVING 1;")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) FROM t HAVING COUNT(*)>0;"));
  success(*compile(Dialect::SQLite,"SELECT custom_aggregate(n) FROM t HAVING custom_aggregate(n)>0;"));
  success(*compile(Dialect::PostgreSQL,"SELECT custom_aggregate(n),COUNT(*) FROM t;"));
  auto featureSource=compile(Dialect::PostgreSQL,"SELECT SUM(SUM(n)) OVER() FROM t;");success(*featureSource);
  auto features=inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL);
  CHECK(features && features->aggregate && features->window);
  CHECK(!inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL,1));
  CHECK(!inspectQueryFeatures(featureSource->model.front(),Dialect::PostgreSQL,100,[]{return true;}));
  for(auto dialect:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    for(auto sql:{"SELECT id,COUNT(*) FROM t;","SELECT id FROM t HAVING COUNT(*)>1;",
                  "SELECT SUM(id),SUM(n) OVER() FROM t;"})
      CHECK(!compile(dialect,sql)->ok());
    for(auto sql:{"SELECT COUNT(*) FROM t;","SELECT id+1,SUM(n) FROM t GROUP BY id;",
                  "SELECT id+1,SUM(n) FROM t GROUP BY id+1;",
                  "SELECT SUM(SUM(n)) OVER() FROM t;",
                  "SELECT COUNT(*) OVER() FROM t ORDER BY SUM(n);"})success(*compile(dialect,sql));
  }
  for(auto dialect:{Dialect::Oracle,Dialect::SQLServer}) {
    CHECK(!compile(dialect,"SELECT id,n,SUM(n) FROM t GROUP BY id;")->ok());
    CHECK(!compile(dialect,"SELECT id,SUM(n) FROM t GROUP BY id+1;")->ok());
    success(*compile(dialect,"SELECT t.id,SUM(t.n) FROM t GROUP BY id;"));
  }
  success(*compile(Dialect::PostgreSQL,"SELECT id,SUM(n) FROM t GROUP BY 1;"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(n) FROM t GROUP BY 1;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER PRIMARY KEY DEFERRABLE,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT id,SUM(n) FROM t GROUP BY 3;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"WITH q AS(SELECT 1 id,2 n) SELECT id,n,COUNT(*) FROM q GROUP BY id;")->ok());
  // Bare columns can be enabled in MySQL/SQLite; do not invent session modes.
  success(*compile(Dialect::MySQL,"SELECT id,COUNT(*) FROM t;"));
  success(*compile(Dialect::SQLite,"SELECT id,COUNT(*) FROM t;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER PRIMARY KEY,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;"));
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER);SELECT id,n,COUNT(*) FROM t GROUP BY id;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));SELECT n,COUNT(*) FROM t GROUP BY id;")->ok());
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));SELECT id,n,COUNT(*) FROM t GROUP BY id,n;"));
}

void postgresqlSourceStructure() {
  const auto native=[&](const std::string &sql) {
    auto c=compile(Dialect::PostgreSQL,sql); success(*c);
    ModelProgram owned=c->model; c.reset();
    const auto generated=generateSql(owned,Dialect::PostgreSQL);
    CHECK(generated.ok()); success(*compile(Dialect::PostgreSQL,generated.sql));
    return generated.sql;
  };
  const auto windows=native("SELECT SUM(n) OVER w,SUM(n) OVER(w) FROM generate_series(2,4) AS g(n) WINDOW base AS(),w AS(base ORDER BY n ASC),unused AS();");
  CHECK(windows.find("OVER \"w\"")!=std::string::npos);
  CHECK(windows.find("OVER (\"w\"")!=std::string::npos);
  CHECK(windows.find("WINDOW \"base\" AS ()")!=std::string::npos);
  CHECK(windows.find("\"unused\" AS ()")!=std::string::npos);
  CHECK(windows.find(" ASC")!=std::string::npos);
  CHECK(native("SELECT generate_series FROM generate_series(2,4);").find(" AS ")==std::string::npos);
  CHECK(native("SELECT n,ordinality FROM generate_series(2,4) WITH ORDINALITY AS g(n);").find("AS \"g\"(\"n\")")!=std::string::npos);
  CHECK(native("SELECT a.n,b.n FROM generate_series(2,4) AS a(n) JOIN LATERAL(SELECT a.n+7 AS n) AS b ON TRUE;").find("INNER JOIN LATERAL")!=std::string::npos);
  CHECK(native("CREATE TABLE audit_items(id SERIAL PRIMARY KEY NOT NULL,UNIQUE(id),cost INT NOT NULL DEFAULT 17);").find("PRIMARY KEY NOT NULL")!=std::string::npos);
  CHECK(native("SELECT CASE WHEN TRUE THEN 17 END;").find("ELSE")==std::string::npos);
  CHECK(native("SELECT CASE WHEN TRUE THEN 17 ELSE NULL END;").find("ELSE NULL")!=std::string::npos);
  auto c=compile(Dialect::PostgreSQL,"SELECT ARRAY[17,23];"); success(*c);
  auto owned=c->model;
  CHECK(owned.queries[0].projections[0].implicitAlias);
  owned.queries[0].projections[0].alias="renamed";
  CHECK(generateSql(owned,Dialect::PostgreSQL).sql.find("AS \"renamed\"")!=std::string::npos);
  c=compile(Dialect::PostgreSQL,"SELECT CASE WHEN TRUE THEN 17 END;"); success(*c);
  owned=c->model;
  auto &conditional=owned.queries[0].expressions[owned.queries[0].projections[0].expression];
  auto &fallback=owned.queries[0].expressions[conditional.operands.back()];
  fallback.kind=ExprKind::Number; fallback.value="31";
  CHECK(generateSql(owned,Dialect::PostgreSQL).sql.find("ELSE 31")!=std::string::npos);
  c=compile(Dialect::PostgreSQL,"SELECT SUM(n) OVER w FROM generate_series(2,4) AS g(n) WINDOW w AS(ORDER BY n ASC);"); success(*c);
  owned=c->model;
  auto &q=owned.queries[0];
  auto &window=q.expressions[q.projections[0].expression];
  const auto standalone=generateExpression(owned,owned.roots[0],q.projections[0].expression,Dialect::PostgreSQL);
  CHECK(standalone.ok() && standalone.sql.find(" OVER (")!=std::string::npos);
  CHECK(standalone.sql.find("OVER \"w\"")==std::string::npos);
  CHECK(window.extraOrEmpty().windowSource && window.extraOrEmpty().windowSource->bare);
  window.extraMut().window->ordering[0].descending=true;
  const auto changed=generateSql(owned,Dialect::PostgreSQL);
  CHECK(changed.ok() && changed.sql.find("OVER \"w\"")==std::string::npos);
  CHECK(changed.sql.find(" DESC")!=std::string::npos);
  success(*compile(Dialect::PostgreSQL,changed.sql));
  GenerationOptions stopped; stopped.shouldStop=[] {return true;};
  const auto cancelled=generateSql(owned,Dialect::PostgreSQL,stopped);
  CHECK(!cancelled.ok() && cancelled.sql.empty());
  c=compile(Dialect::PostgreSQL,"SELECT a.n,b.n,c.n FROM (VALUES(1)) AS a(n),(VALUES(2)) AS b(n) CROSS JOIN (VALUES(3)) AS c(n);"); success(*c);
  owned=c->model;
  auto &relations=owned.queries[0].relations;
  auto comma=std::find_if(relations.begin(),relations.end(),[](const auto &r){return r.comma;});
  auto joined=std::find_if(relations.begin(),relations.end(),[](const auto &r){return r.left && !r.comma;});
  CHECK(comma!=relations.end() && joined!=relations.end());
  // Keep the relation acyclic while moving a comma list into an explicit JOIN operand.
  comma->right=joined->left;
  joined->left=static_cast<RelationId>(comma-relations.begin()+1);
  owned.queries[0].from=static_cast<RelationId>(joined-relations.begin()+1);
  const auto unsafe=generateSql(owned,Dialect::PostgreSQL);
  CHECK(!unsafe.ok() && unsafe.sql.empty());
  for(const auto *sql:{"SELECT SUM(n) OVER missing FROM generate_series(2,4) AS g(n);",
      "SELECT 17 WINDOW w AS(),w AS();","SELECT 17 WINDOW a AS(b),b AS(a);",
      "SELECT SUM(n) OVER(w PARTITION BY n) FROM generate_series(2,4) AS g(n) WINDOW w AS();"}) {
    c=compile(Dialect::PostgreSQL,sql);
    CHECK(c->syntaxValid && !c->ok() && c->model.empty());
    CHECK(!compile(Dialect::PostgreSQL,std::string(sql)+"SELECT (;")->syntaxValid);
  }
  for(const auto *clause:{"PARTITION BY item_id","ORDER BY item_id"}) {
    c=compile(Dialect::PostgreSQL,std::string("SELECT COUNT(*) FROM (VALUES(17),(23)) AS audit_items(item_id) WINDOW unused AS(")+clause+");");
    CHECK(c->syntaxValid && !c->ok() && has(*c,DiagnosticCode::InvalidQueryShape));
  }
}

void namedWindowsAndSemanticRules() {
  const auto copiedFrame=compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);");
  CHECK(copiedFrame->syntaxValid && !copiedFrame->ok() && has(*copiedFrame,DiagnosticCode::InvalidQueryShape));
  CHECK(copiedFrame->model.empty());
  const auto unsafe=generateSql(copiedFrame->model,Dialect::PostgreSQL);
  CHECK(!unsafe.ok() && unsafe.sql.empty());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);SELECT (; ")->syntaxValid);
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::SQLite}) {
    auto c=compile(d,"SELECT x+SUM(x) OVER w AS total,ROW_NUMBER() OVER w FROM t WINDOW w AS(PARTITION BY g ORDER BY x ROWS BETWEEN 1 PRECEDING AND CURRENT ROW) ORDER BY total;");success(*c);
    CHECK(c->model[0].namedWindows.size()==1);const auto &q=c->model[0];
    CHECK(q.namedWindows[0].keys.size()==3);
    for(const auto &e:q.expressions)for(auto child:e.operands)CHECK(child>0 && child<q.expressions.size());
    auto generated=generateSql(c->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));CHECK(generated.sql.find("window:")==std::string::npos);
    c=compile(d,"SELECT SUM(x) OVER(w ROWS UNBOUNDED PRECEDING) FROM t WINDOW w AS(PARTITION BY g ORDER BY x);");success(*c);
    c=compile(d,"SELECT SUM(x) OVER w2 FROM t WINDOW w AS(PARTITION BY g),w2 AS(w ORDER BY x);");success(*c);
    for(auto bad:{"SELECT SUM(x) OVER missing FROM t;","SELECT SUM(x) OVER w FROM t WINDOW w AS(),w AS();","SELECT SUM(x) OVER(w ORDER BY y) FROM t WINDOW w AS(ORDER BY x);","SELECT SUM(x) OVER(w) FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING);","SELECT (SELECT SUM(y) OVER w FROM u) FROM t WINDOW w AS();"}) CHECK(!compile(d,bad)->ok());
    auto formatted=formatSql(d,"select sum(x) over w from t window w as(partition by g order by x);");CHECK(formatted.ok());CHECK(formatted.sql.find("\nWINDOW")!=std::string::npos);CHECK(formatted.sql.find("PARTITION BY")!=std::string::npos);
    for(auto sql:{"SELECT SUM(x) OVER(ORDER BY x RANGE BETWEEN 1 PRECEDING AND CURRENT ROW) FROM t;","SELECT SUM(SUM(x)) OVER(ORDER BY g) FROM t GROUP BY g;"})success(*compile(d,sql));
  }
  success(*compile(Dialect::MySQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS(PARTITION BY g);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS();")->ok());
  CHECK(!compile(Dialect::MySQL,"SELECT SUM(x) OVER w1 FROM t WINDOW w1 AS(w2),w2 AS(w1);")->ok());
  for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle}) {
    const auto from=d==Dialect::Oracle?" FROM dual":" FROM t";
    for(auto expression:{"ROW_NUMBER()","COUNT()","SUM(DISTINCT *)","SUM(ROW_NUMBER() OVER(ORDER BY x))","SUM(AVG(x))"})CHECK(!compile(d,std::string("SELECT ")+expression+from)->ok());
    CHECK(!compile(d,std::string("SELECT x")+from+" WHERE ROW_NUMBER() OVER(ORDER BY x)=1")->ok());
    CHECK(!compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS -1 PRECEDING)")+from)->ok());
    if(d!=Dialect::PostgreSQL)CHECK(!compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS 1.5 PRECEDING)")+from)->ok());
    else success(*compile(d,std::string("SELECT SUM(x) OVER(ORDER BY x ROWS 1.5 PRECEDING)")+from));
    CHECK(!compile(d,std::string("SELECT LAG(x,x,x,x) OVER(ORDER BY x)")+from)->ok());
  }
  CHECK(!compile(Dialect::SQLServer,"SELECT ROW_NUMBER() OVER() FROM t")->ok());
  success(*compile(Dialect::MySQL,"SELECT COUNT(DISTINCT a,b) FROM t"));
  success(*compile(Dialect::SQLite,"SELECT MAX(a,b),MIN(a,b) FROM t"));
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"x",ValueType::Integer}};catalog.tables.push_back(table);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x FROM t WINDOW unused AS(ORDER BY absent)",{},&catalog)->ok());
}

void sqlServerNamedWindows() {
  constexpr auto server = Dialect::SQLServer;
  LanguageOptions current;
  current.sqlServerMajor = 16;
  current.sqlServerCompatibilityLevel = 160;
  auto older = current;
  older.sqlServerCompatibilityLevel = 150;
  const auto sql = "SELECT SUM(v) OVER child AS total FROM t "
      "WINDOW child AS (base PARTITION BY bucket), base AS (ORDER BY id ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) "
      "ORDER BY id";
  const auto parsed = compile(server, sql, current);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &window = projection(*parsed);
  CHECK(q.namedWindows.size() == 2);
  CHECK(window.extraOrEmpty().window && window.extraOrEmpty().window->partitions == 1 && window.extraOrEmpty().window->ordering.size() == 1 &&
        window.extraOrEmpty().window->frameUnit == "ROWS" && window.extraOrEmpty().window->start == WindowBound::Preceding &&
        window.extraOrEmpty().window->end == WindowBound::CurrentRow && window.operands.size() == 4);
  CHECK(q.expressions.at(window.operands[1]).name.front() == "bucket");
  CHECK(q.expressions.at(window.operands[2]).name.front() == "id");
  CHECK(q.expressions.at(window.operands[3]).value == "2");
  CHECK(has(*compile(server, sql, older), DiagnosticCode::UnsupportedVersion));
  auto previousServer = current;
  previousServer.sqlServerMajor = 15;
  CHECK(has(*compile(server, sql, previousServer), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(server, "SELECT 1 WINDOW w AS ()", older), DiagnosticCode::UnsupportedVersion));
  const auto generated = generateSql(parsed->model, server);
  CHECK(generated.ok() && generated.sql.find("WINDOW") == std::string::npos);
  const auto inlined = compile(server, generated.sql, older);
  success(*inlined);
  CHECK(projection(*inlined).extraOrEmpty().window->partitions == 1);
  FormatOptions formatting;
  formatting.language = current;
  const auto formatted = formatSql(server, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("WINDOW") != std::string::npos);
  success(*compile(server, formatted.sql, current));
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = previousServer;
  const auto converted = convertSql(server, server, sql, conversion);
  CHECK(converted.ok() && converted.sql.find("WINDOW") == std::string::npos);
  CHECK(std::count_if(converted.changes.begin(), converted.changes.end(), [](const auto &change) {
          return change.kind == ConversionChangeKind::WindowDeclaration;
        }) == 2);
  success(*compile(server, converted.sql, previousServer));
  auto caseSensitive = current;
  caseSensitive.sqlServerCaseSensitiveIdentifiers = true;
  success(*compile(server, "SELECT SUM(v) OVER A FROM t WINDOW A AS (), a AS ()", caseSensitive));
  CHECK(!compile(server, "SELECT SUM(v) OVER A FROM t WINDOW a AS ()", caseSensitive)->ok());
  success(*compile(server, "SELECT SUM(v) OVER A FROM t WINDOW a AS ()", current));
  for (const auto *valid : {
         "SELECT SUM(v) OVER (Base) FROM t WINDOW base AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",
         "SELECT SUM(v) OVER (base ORDER BY id) FROM t WINDOW base AS (PARTITION BY bucket)",
         "SELECT id FROM t WINDOW win AS (ORDER BY id) ORDER BY SUM(v) OVER win",
         "SELECT FIRST_VALUE(v) IGNORE NULLS OVER [Working] FROM t WINDOW [working] AS (ORDER BY id)"}) {
    success(*compile(server, valid, current));
  }
  for (const auto *invalid : {
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (b), b AS (a)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (b)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (), A AS ()",
         "SELECT SUM(v) OVER (a PARTITION BY x) FROM t WINDOW a AS (PARTITION BY y)",
         "SELECT SUM(v) OVER (a ORDER BY x) FROM t WINDOW a AS (ORDER BY y)",
         "SELECT SUM(v) OVER (a ROWS 1 PRECEDING) FROM t WINDOW a AS (ORDER BY y ROWS CURRENT ROW)",
         "SELECT SUM(v) OVER a FROM t WINDOW a AS (ROWS CURRENT ROW)",
         "SELECT (SELECT SUM(v) OVER a FROM inner_t) FROM t WINDOW a AS (ORDER BY id)"}) {
    CHECK(has(*compile(server, invalid, current), DiagnosticCode::InvalidQueryShape) ||
          !compile(server, invalid, current)->syntaxValid);
  }
}

void windowsAndDialectDiagnostics() {
  for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer,Dialect::SQLite,Dialect::MariaDB,Dialect::OceanBase}){
    for(auto source:{"SELECT ROW_NUMBER() OVER(PARTITION BY user_id ORDER BY created_at DESC) AS rn FROM orders",
        "WITH valid_orders AS(SELECT user_id,total_amt FROM orders), totals AS(SELECT user_id,SUM(total_amt) AS lifetime_amt,RANK() OVER(ORDER BY SUM(total_amt) DESC) AS amt_rank FROM valid_orders GROUP BY user_id) SELECT * FROM totals",
        "SELECT SUM(amount) OVER(PARTITION BY user_id ORDER BY id ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) FROM orders",
        "SELECT COUNT(*) OVER(), SUM(amount) OVER(ORDER BY id RANGE UNBOUNDED PRECEDING) FROM orders"}){
      auto c=compile(d,source);success(*c);auto generated=generateSql(c->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));CHECK(dumpAST(*c).find("\"window\"")!=std::string::npos);CHECK(dumpModel(*c).find("\"partitions\"")!=std::string::npos);
      ModelProgram owned=c->model;c.reset();CHECK(generateSql(owned,d).ok());
    }
  }
  auto mysql=compile(Dialect::MySQL,"INSERT INTO hot_products(product_id,rank_no) WITH sales AS(SELECT id FROM products) SELECT id,ROW_NUMBER() OVER(ORDER BY id DESC) FROM sales ON CONFLICT(product_id) DO UPDATE SET rank_no=EXCLUDED.rank_no");
  CHECK(!mysql->ok());CHECK(!has(*mysql,DiagnosticCode::UnsupportedSyntax));CHECK(mysql->diagnostics[0].message.find("ON DUPLICATE KEY UPDATE")!=std::string::npos);
  for(auto bad:{"SELECT ROW_NUMBER() OVER(ORDER BY) FROM t","SELECT 1 OVER() FROM t","SELECT SUM(x) OVER(ROWS BETWEEN CURRENT ROW AND 1 PRECEDING) FROM t","SELECT SUM(x) OVER(ROWS UNBOUNDED FOLLOWING) FROM t"})CHECK(!compile(Dialect::MySQL,bad)->ok());
  MemoryCatalog cat;cat.tables.push_back({"owned","public","orders",{{"id",ValueType::Integer},{"amount",ValueType::Integer}}});
  auto missing=compile(Dialect::PostgreSQL,"SELECT SUM(amount) OVER(PARTITION BY absent ORDER BY id) FROM orders",{},&cat,{"owned","public"});CHECK(has(*missing,DiagnosticCode::UnknownColumn));
}

void crossDialectClauseSemantics() {
  for (auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                       Dialect::SQLServer, Dialect::SQLite, Dialect::MariaDB,
                       Dialect::OceanBase}) {
    MemoryCatalog catalog;
    TableDefinition table;
    table.name = dialect == Dialect::Oracle ? "ITEMS" : "items";
    table.columns = {{dialect == Dialect::Oracle ? "ID" : "id", ValueType::Integer},
                     {dialect == Dialect::Oracle ? "QTY" : "qty", ValueType::Integer}};
    catalog.tables.push_back(table);
    const auto expect = [&](const std::string &sql, DiagnosticCode code,
                            std::string_view span, std::string_view explanation) {
      auto c = compile(dialect, sql, {}, &catalog);
      if (!std::any_of(c->diagnostics.begin(), c->diagnostics.end(), [&](const auto &d) {
            return d.code == code && c->source.slice(d.range) == span &&
                   d.message.find(explanation) != std::string::npos;
          })) {
        throw std::runtime_error(dialectName(dialect) + std::string(" ") + sql +
            (c->diagnostics.empty() ? " was accepted" : " produced " + c->diagnostics.front().message));
      }
    };
    const auto shape = DiagnosticCode::InvalidQueryShape;
    success(*compile(dialect, "SELECT SUM(qty) OVER(ORDER BY id), "
                    "ROW_NUMBER() OVER(ORDER BY id) FROM items", {}, &catalog));
    expect("SELECT ABS(qty) OVER(ORDER BY id) FROM items", shape, "ABS(qty)",
           "OVER requires an aggregate or window function");
    expect("UPDATE items SET qty=ROW_NUMBER() OVER(ORDER BY id)", shape,
           "ROW_NUMBER() OVER(ORDER BY id)", "window functions are not allowed");
    expect("DELETE FROM items WHERE SUM(qty)>1", shape, "SUM(qty)",
           "aggregate functions are not allowed");
    expect("CREATE TABLE draft (id INTEGER, CHECK (SUM(id)>0))", shape,
           "SUM(id)", "aggregate");
    expect("CREATE TABLE draft (id INTEGER DEFAULT (SUM(1)))", shape,
           "SUM(1)", "aggregate");
    const std::string subquery = dialect == Dialect::Oracle ? "(SELECT 1 FROM dual)" : "(SELECT 1)";
    expect("CREATE TABLE draft (id INTEGER, CHECK (id > " + subquery + "))",
           shape, subquery, "subqueries are not allowed in CHECK constraints");
    expect("CREATE TABLE draft (id INTEGER DEFAULT (" + subquery + "))",
           shape, subquery, "subqueries are not allowed in column defaults");
    success(*compile(dialect, "CREATE TABLE draft (id INTEGER DEFAULT (1), "
                     "CHECK (id > 0))", {}, &catalog));
    expect("INSERT INTO items (id, absent) VALUES (1,2)",
           DiagnosticCode::UnknownColumn, "absent", "unknown INSERT column");
    expect("INSERT INTO items (id, id) VALUES (1,2)", shape, "id", "duplicate INSERT column");
    expect("INSERT INTO items VALUES (1,2,3)", shape, "1,2,3", "more values");
    const std::string source = "SELECT 1,2,3 FROM items";
    expect("INSERT INTO items " + source, shape, source, "more values");
    expect("INSERT INTO items (qty) " + source, shape, source, "counts differ");
    success(*compile(dialect, "INSERT INTO items (id, qty) SELECT id, qty FROM items", {}, &catalog));
    catalog.tables.front().complete = false;
    success(*compile(dialect, "INSERT INTO items (absent) VALUES (1)", {}, &catalog));
    success(*compile(dialect, "INSERT INTO items VALUES (1,2,3)", {}, &catalog));
  }
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "", "t", {{"id", ValueType::Integer}}});
  const auto aliasCase = compile(Dialect::MySQL, "INSERT INTO t (ID) VALUES (1)", {}, &catalog);
  success(*aliasCase);
  const auto duplicate = compile(Dialect::MySQL,
      "INSERT INTO t (id, ID) VALUES (1,2)", {}, &catalog);
  CHECK(!duplicate->ok() && duplicate->source.slice(duplicate->diagnostics.front().range) == "ID");
  const auto pg = Dialect::PostgreSQL;
  CHECK(!compile(pg, "CREATE INDEX ix ON t ((SUM(id)))")->ok());
  CHECK(!compile(pg, "CREATE INDEX ix ON t (id) WHERE SUM(id)>0")->ok());
  CHECK(!compile(pg, "CALL p(SUM(1))")->ok());
  CHECK(!compile(pg, "INSERT INTO t (id) VALUES (1) "
                     "ON CONFLICT (id) DO UPDATE SET id=2 WHERE SUM(id)>0")->ok());
  success(*compile(pg, "INSERT INTO t (id) VALUES (1) "
                       "ON CONFLICT (id) DO UPDATE SET id=2 "
                       "WHERE (SELECT SUM(id) FROM t)>0"));
}

void windowExclusionsAndTypedFrames() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite})for(auto mode:{"NO OTHERS","CURRENT ROW","GROUP","TIES"}) {
    auto sql=std::string("SELECT COUNT(*) OVER(ORDER BY x ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE ")+mode+") FROM t;";
    auto c=compile(dialect,sql);success(*c);const auto &q=c->model.front();const auto &e=q.expressions[q.projections[0].expression];
    CHECK(e.extraOrEmpty().window && std::string(windowExclusionName(e.extraOrEmpty().window->exclusion))==mode);
    CHECK(dumpAST(*c).find("exclusion")!=std::string::npos && dumpModel(*c).find(mode)!=std::string::npos);
    auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    CHECK(generated.sql.find(std::string("EXCLUDE ")+mode)!=std::string::npos);
    auto formatted=formatSql(dialect,sql);CHECK(formatted.ok() && formatted.syntaxSupported);success(*compile(dialect,formatted.sql));CHECK(formatSql(dialect,formatted.sql).sql==formatted.sql);
    auto model=c->model;c.reset();CHECK(generateSql(model,dialect).ok());
  }
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER w FROM t WINDOW w AS(ORDER BY x GROUPS BETWEEN 1 PRECEDING AND CURRENT ROW EXCLUDE TIES);"));
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) OVER w FROM t WINDOW base AS(ORDER BY x),w AS(base ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT ROW);"));
  for(auto dialect:{Dialect::MySQL,Dialect::SQLServer,Dialect::Oracle})CHECK(!compile(dialect,"SELECT COUNT(*) OVER(ORDER BY x ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT ROW) FROM t;")->ok());
  for(auto sql:{"SELECT COUNT(*) OVER(EXCLUDE TIES);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE OTHER);","SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES EXCLUDE GROUP);"})CHECK(!compile(Dialect::PostgreSQL,sql)->ok());
  auto c=compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES);");success(*c);
  CHECK(!generateSql(c->model,Dialect::MySQL).ok());auto bad=c->model;bad.queries.front().expressions.at(bad.front().projections[0].expression).extraMut().window->exclusion=static_cast<WindowExclusion>(99);CHECK(!generateSql(bad,Dialect::PostgreSQL).ok());
  for(auto dialect:{Dialect::PostgreSQL,Dialect::MySQL}) {
    const auto offset=dialect==Dialect::MySQL?"INTERVAL 1 DAY":"INTERVAL '1' DAY";
    success(*compile(dialect,std::string("SELECT COUNT(*) OVER(ORDER BY DATE '2024-01-01' RANGE ")+offset+" PRECEDING);"));
    CHECK(!compile(dialect,"SELECT COUNT(*) OVER(ORDER BY DATE '2024-01-01' RANGE 1 PRECEDING);")->ok());
    CHECK(!compile(dialect,std::string("SELECT COUNT(*) OVER(ORDER BY CAST(1 AS ")+(dialect==Dialect::MySQL?"SIGNED":"INTEGER")+") RANGE "+offset+" PRECEDING);")->ok());
    CHECK(!compile(dialect,std::string("SELECT COUNT(*) OVER(ROWS ")+offset+" PRECEDING);")->ok());
  }
  success(*compile(Dialect::MySQL,"SELECT 1 WINDOW w AS(ORDER BY DATE '2024-01-01' RANGE INTERVAL 1 DAY PRECEDING);"));
  CHECK(!compile(Dialect::MySQL,"SELECT 1 WINDOW w AS(ORDER BY DATE '2024-01-01' RANGE 1 PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 FROM t WINDOW w AS(ORDER BY n ROWS n PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 WINDOW w AS(ROWS INTERVAL '1' DAY PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT 1 WINDOW w AS(ROWS SUM(1) PRECEDING);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS SUM(1) PRECEDING);")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) OVER(ROWS TRUE PRECEDING);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) OVER(ROWS NULL PRECEDING);")->ok());
}

void sourcePreservingFormatting() {
  std::vector<std::pair<Dialect,std::string>> corpus = {
    {Dialect::PostgreSQL,"select count(*) over(order by x rows between unbounded preceding and unbounded following exclude ties) from t;"},
    {Dialect::SQLite,"select count(*) over w from t window w as(order by x groups 1 preceding exclude current row);"},
    {Dialect::MySQL,"select count(*) over(order by date '2024-01-01' range interval 1 day preceding);"},
    {Dialect::MySQL,"select MixedCase, begin from SensitiveTable where id=1 and x between 2 and 3;"},
    {Dialect::PostgreSQL,"with q as(select a,b from t),r as(select * from q) select case when a>0 then a else 0 end as answer,b from r left join t on t.a=r.a where exists(select 1 from t where t.a=r.a) order by a;"},
    {Dialect::MySQL,"insert into t(a,b) values(1,2),(3,4);insert into t select a,b from q;update t set a=1,long_column=2 where id=3;delete from t where a=1;"},
    {Dialect::SQLite,"begin immediate; update t set a=1; savepoint mark; rollback to mark; commit;"},
    {Dialect::MySQL,"create table t(id int primary key,name varchar(50),constraint ck check(id>0));alter table t add column x int,add column y int;create index ix on t(x,y);drop table t;"},
    {Dialect::MySQL,"DELIMITER $$\nCREATE PROCEDURE p(IN n INT,OUT v INT) BEGIN DECLARE x INT DEFAULT 0; IF n>0 THEN SET v=n; ELSE SET v=0; END IF; WHILE x<n DO SET x=x+1; END WHILE; SELECT x; END$$\nDELIMITER ;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN RETURN n+1; END//\nDELIMITER ;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN CASE n WHEN 1 THEN RETURN CASE WHEN n=1 THEN 2 ELSE 0 END; ELSE RETURN 3; END CASE; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"create function f(n int) returns int language plpgsql as $body$begin case when n>0 then return n+1; else return 0; end case; end;$body$;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN REPEAT SET n=n+1; UNTIL n>=3 END REPEAT; RETURN n; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"CREATE FUNCTION f(n INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN LOOP n:=n+1; CASE WHEN n>2 THEN EXIT WHEN n>=3; ELSE NULL; END CASE; END LOOP; RETURN n; END; $$;"},
    {Dialect::MySQL,"DELIMITER //\nCREATE FUNCTION f(n INT) RETURNS INT BEGIN first_loop: REPEAT SET n=n+1; IF n<1 THEN ITERATE first_loop; END IF; UNTIL n>2 END REPEAT first_loop; RETURN n; END//\nDELIMITER ;"},
    {Dialect::PostgreSQL,"CREATE FUNCTION f(n INT) RETURNS INT LANGUAGE plpgsql AS $$ BEGIN <<again>> LOOP n:=n+1; CASE WHEN n>2 THEN EXIT again WHEN n>=3; ELSE CONTINUE again; END CASE; END LOOP again; RETURN n; END; $$;"},
    {Dialect::PostgreSQL,"create function f(n int) returns int language plpgsql as $body$declare x int; begin if n>0 then return n+1; else return 0; end if; end;$body$;"},
    {Dialect::PostgreSQL,"create function f() returns int as $$select 1+2;$$ language sql;"},
    {Dialect::PostgreSQL,"create function f() returns text as $$not a SQL body$$ language python;"},
    {Dialect::Oracle,"CREATE OR REPLACE PROCEDURE p(n IN NUMBER) AS x NUMBER; BEGIN IF n>0 THEN x:=n; ELSE x:=0; END IF; EXCEPTION WHEN OTHERS THEN RAISE; END;\n/"},
    {Dialect::Oracle,"CREATE OR REPLACE PACKAGE BODY pkg AS PROCEDURE p IS x NUMBER; BEGIN x:=1; END p; END pkg;\n/"},
    {Dialect::SQLServer,"CREATE PROCEDURE p @n int AS BEGIN IF @n>0 BEGIN SELECT @n; END ELSE BEGIN SELECT 0; END; END;\nGO"},
    {Dialect::SQLite,"select \"Odd Name\",'中 文',0.5,-1 from \"T\"; -- keep this\n/* comment */ select 2;"},
    {Dialect::PostgreSQL,"create table intervals(a interval year to month,b interval day to second(3)[]);select cast('1 second' as interval hour to second(2));"},
    {Dialect::Oracle,"create table intervals(a interval year(3) to month,b interval day(4) to second(0));"},
    {Dialect::PostgreSQL,"select interval '1-2' year to month,interval '1:02:03.1234' hour to second(3),extract(year from date '2024-01-01');"},
    {Dialect::MySQL,"select date '2024-01-01'+interval 1 day,extract(day_hour from timestamp '2024-01-01 12:00:00'),interval(23,1,15,17,30);"},
    {Dialect::Oracle,"select interval '123-2' year(3) to month,interval '30.12345' second(2,4),extract(year from date '2024-01-01') from sys.dual;"},
    {Dialect::PostgreSQL,"select date '2024-02-29', timestamp(3) with time zone '2024-02-29 12:34:56.123+08', interval '1 day', numeric(6,-2) '12345';"},
    {Dialect::MySQL,"select date '2024-02-29', time '12:34:56', timestamp '2024-02-29 12:34:56', DATE('2024-01-01') 'alias';"},
    {Dialect::Oracle,"select date '2024-02-29',timestamp '2024-02-29 12:34:56' from sys.dual;"},
    {Dialect::MySQL,"select /*+ MAX_EXECUTION_TIME(1000) */ a from t; /*!40101 SET @x=1 */;"},
    {Dialect::PostgreSQL,"select 'a'\n'b', E'a\\nb', $$raw ; begin end$$, x::text from t;"},
    {Dialect::SQLServer,"select [Name],N'a b' from [MixedCase] where [id]=@id;"}
  };
  for(auto& item:corpus) {
    for(auto preset:{"Readable","Compact","Expanded"}) {
      auto style=formatPreset(preset);
      for(int variant=0;variant<3;++variant) {
        if(variant==1){style.commaPosition=CommaPosition::Leading;style.lineEnding=LineEnding::CRLF;style.finalNewline=true;}
        if(variant==2){style.keywordCase=KeywordCase::Lower;style.useTabs=true;style.spacesInParentheses=true;}
        auto a=formatSql(item.first,item.second,style);
        if(!a.ok())throw std::runtime_error(std::string(preset)+": "+a.diagnostics[0].message+" SQL="+item.second);
        auto b=formatSql(item.first,a.sql,style);
        if(!b.ok() || a.sql!=b.sql)throw std::runtime_error("not idempotent: "+a.sql+"\nSECOND:\n"+b.sql);
        CHECK(!a.mapping.empty());
        for(const auto& map:a.mapping){CHECK(map.before.end<=item.second.size());CHECK(map.after.end<=a.sql.size());}
      }
    }
  }
  {
    for (const auto &profile : {std::string("duckdb"), std::string("clickhouse"),
                               std::string("starrocks"), std::string("doris")}) {
      const auto dialect = parseDialectProfile(profile);
      CHECK(dialect);
      FormatOptions options;
      options.language.extension = dialect->extension;
      const std::string modifier = profile == "clickhouse" || profile == "doris" ? "EXCEPT" : "EXCLUDE";
      const std::string column = profile == "doris" ? "s.removed" : "removed";
      const std::string sql = "select s.* " + modifier + "(" + column + ") from sales s;";
      const auto formatted = formatSql(dialect->dialect, sql, {}, options);
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatted.sql.find("s.* " + modifier + " (" + column + ")") != std::string::npos);
      CHECK(formatSql(dialect->dialect, formatted.sql, {}, options).sql == formatted.sql);
      const auto parsed = compile(dialect->dialect, formatted.sql, options.language);
      success(*parsed);
      CHECK(!generateSql(parsed->model, dialect->dialect).ok());
    }
  }
  auto names=formatSql(Dialect::MySQL,"select MixedCase from SensitiveTable;");
  {
    FormatOptions options;
    options.language.extension = SqlExtension::StarRocks;
    const std::string sql = "select id from sales qualify row_number() over (order by amount) = 1;";
    const auto formatted = formatSql(Dialect::MySQL, sql, {}, options);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("\nQUALIFY ") != std::string::npos);
    CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, options).sql == formatted.sql);
    const auto parsed = compile(Dialect::MySQL, formatted.sql, options.language);
    success(*parsed);
    CHECK(parsed->model.at(parsed->model.roots.front() - 1).qualify != 0);
  }
  CHECK(names.sql.find("MixedCase")!=std::string::npos);
  CHECK(names.sql.find("SensitiveTable")!=std::string::npos);
  for (const auto *preset : {"Readable", "Compact", "Expanded"}) {
    const auto style = formatPreset(preset);
    const auto routine = formatSql(Dialect::MySQL,
        "CREATE DEFINER = `root` @ `localhost` FUNCTION f() RETURNS INT DETERMINISTIC RETURN 1;", style);
    CHECK(routine.ok());
    CHECK(routine.sql.find("`root`@`localhost`") != std::string::npos);
    const auto view = formatSql(Dialect::MySQL,
        "CREATE DEFINER = 'admin' @ 'localhost' VIEW v AS SELECT 1;", style);
    CHECK(view.ok());
    CHECK(view.sql.find("'admin'@'localhost'") != std::string::npos);
    CHECK(compile(Dialect::MySQL, view.sql)->ok());
    const auto variables = formatSql(Dialect::MySQL,
        "SELECT @x, @@session.sql_mode;", style);
    CHECK(variables.ok());
    CHECK(variables.sql.find("@x") != std::string::npos);
    CHECK(variables.sql.find("@@session.sql_mode") != std::string::npos);
  }
  auto noBody=FormatStyle{};noBody.formatRoutineBodies=false;
  auto routine=formatSql(Dialect::PostgreSQL,"create function f() returns int as $$select 1+2;$$ language sql;",noBody);
  CHECK(routine.ok());CHECK(routine.sql.find("$$select 1+2;$$")!=std::string::npos);
  auto hint=formatSql(Dialect::MySQL,"select /*+ MAX_EXECUTION_TIME(1000) */ a from t; /*!40101 SET @x=1 */;");
  CHECK(hint.ok());CHECK(hint.sql.find("/*+ MAX_EXECUTION_TIME(1000) */")!=std::string::npos);CHECK(hint.sql.find("/*!40101 SET @x=1 */")!=std::string::npos);CHECK(hint.sql.find("FROM t")!=std::string::npos || hint.sql.find("from t")!=std::string::npos);
  auto dollars=formatSql(Dialect::MySQL,"DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 'a$$b'; END$$\nDELIMITER ;");
  CHECK(dollars.ok());CHECK(dollars.sql.find("'a$$b'")!=std::string::npos);
  CHECK(!formatSql(Dialect::SQLite,"select 'unterminated").ok());
  CHECK(!formatSql(Dialect::SQLite,"select (1").ok());
  FormatOptions options;options.maxOutputBytes=4;
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  options={};options.language.limits.tokens=2;
  CHECK(!formatSql(Dialect::SQLite,"select a,b,c;",{},options).ok());
  options={};options.language.shouldStop=[]{return true;};
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  options={};options.shouldStop=[]{return true;};
  CHECK(!formatSql(Dialect::SQLite,"select 1;",{},options).ok());
  std::string longList="select ";for(int i=0;i<10000;++i){if(i)longList+=',';longList+="c"+std::to_string(i);}longList+=" from t";
  auto many=formatSql(Dialect::PostgreSQL,longList);CHECK(many.ok());
}

void mergeStatementsAndBranchScopes() {
  const std::string pg="MERGE INTO target_t AS t USING source_t AS s ON t.id=s.id WHEN MATCHED AND s.n<0 THEN DELETE WHEN MATCHED THEN UPDATE SET n=s.n WHEN NOT MATCHED THEN INSERT(id,n) VALUES(s.id,s.n);";
  const std::string ora="MERGE INTO target_t t USING source_t s ON(t.id=s.id) WHEN MATCHED THEN UPDATE SET t.n=s.n WHERE s.n>0 DELETE WHERE t.n=0 WHEN NOT MATCHED THEN INSERT(t.id,t.n) VALUES(s.id,s.n) WHERE s.n>0;";
  const std::string ms="MERGE TOP(10) INTO target_t AS t USING source_t AS s ON t.id=s.id WHEN MATCHED AND s.n<0 THEN DELETE WHEN MATCHED THEN UPDATE SET t.n=s.n WHEN NOT MATCHED BY TARGET THEN INSERT(id,n) VALUES(s.id,s.n) WHEN NOT MATCHED BY SOURCE THEN DELETE;";
  for(auto entry:std::vector<std::pair<Dialect,std::string>>{{Dialect::PostgreSQL,pg},{Dialect::Oracle,ora},{Dialect::SQLServer,ms}}) {
    MemoryCatalog catalog;TableDefinition target;target.name=entry.first==Dialect::Oracle?"TARGET_T":"target_t";target.columns={{entry.first==Dialect::Oracle?"ID":"id",ValueType::Integer},{entry.first==Dialect::Oracle?"N":"n",ValueType::Integer}};catalog.tables.push_back(target);target.name=entry.first==Dialect::Oracle?"SOURCE_T":"source_t";catalog.tables.push_back(target);
    auto c=compile(entry.first,entry.second,{},&catalog);success(*c);CHECK(c->model[0].kind==StatementKind::Merge);CHECK(c->model[0].mergeOn!=0);CHECK(c->model[0].tables.size()==2);CHECK(c->model[0].mergeClauses.size()>=2);
    auto generated=generateSql(c->model,entry.first);CHECK(generated.ok());auto again=compile(entry.first,generated.sql,{},&catalog);success(*again);CHECK(generateSql(again->model,entry.first).sql==generated.sql);
    CHECK(dumpAST(*c).find("\"merge\"")!=std::string::npos);CHECK(dumpModel(*c).find("notMatchedTarget")!=std::string::npos);
    auto formatted=formatSql(entry.first,entry.second);CHECK(formatted.ok());success(*compile(entry.first,formatted.sql,{},&catalog));CHECK(formatSql(entry.first,formatted.sql).sql==formatted.sql);
    const std::string prefix = "MERGE INTO target_t t USING source_t s ON (t.id=s.id) "
                               "WHEN NOT MATCHED THEN INSERT ";
    auto missing = compile(entry.first, prefix + "(absent) VALUES (s.id);", {}, &catalog);
    CHECK(std::any_of(missing->diagnostics.begin(), missing->diagnostics.end(), [&](const auto &d) {
      return d.code == DiagnosticCode::UnknownColumn &&
             missing->source.slice(d.range) == "absent";
    }));
    auto extra = compile(entry.first, prefix + "VALUES (s.id,s.n,3);", {}, &catalog);
    CHECK(std::any_of(extra->diagnostics.begin(), extra->diagnostics.end(), [](const auto &d) {
      return d.code == DiagnosticCode::InvalidQueryShape &&
             d.message.find("more values") != std::string::npos;
    }));
  }
  for(auto text:{"MERGE INTO t USING s ON t.id=s.id;","MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED THEN UPDATE SET n=1;","MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN INSERT(id) VALUES(s.id);","MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE WHEN MATCHED THEN UPDATE SET n=1;"})CHECK(!compile(Dialect::PostgreSQL,text)->ok());
  CHECK(!compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE")->ok());
  CHECK(!compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED AND s.id=1 THEN UPDATE SET n=1 WHEN MATCHED THEN UPDATE SET n=2;")->ok());
  CHECK(!compile(Dialect::Oracle,"MERGE INTO t USING s ON(t.id=s.id) WHEN MATCHED THEN UPDATE SET t.id=s.id;")->ok());
  CHECK(!compile(Dialect::Oracle,"MERGE INTO t USING s ON(t.id=s.id) WHEN MATCHED THEN DELETE;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=1,n=2;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE t(n INTEGER CHECK(n));")->ok());
  CHECK(!compile(Dialect::MySQL,pg)->ok());
  MemoryCatalog catalog;catalog.tables={{"","","t",{{"id",ValueType::Integer},{"n",ValueType::Integer}}},{"","","s",{{"id",ValueType::Integer},{"n",ValueType::Integer}}}};
  CHECK(has(*compile(Dialect::PostgreSQL,"MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED THEN INSERT(id) VALUES(t.id);",{},&catalog),DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::SQLServer,"MERGE INTO t USING s ON t.id=s.id WHEN NOT MATCHED BY SOURCE AND s.n>0 THEN DELETE;",{},&catalog),DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::SQLServer,"MERGE INTO t AS a USING t AS b ON a.id=b.id WHEN MATCHED THEN UPDATE SET a.n=b.n;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"WITH changes AS(SELECT 1 AS id) MERGE INTO t USING changes s ON t.id=s.id WHEN MATCHED THEN DO NOTHING;",{},&catalog));
}

void postgresSearchPathContexts() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  TableDefinition table;
  table.database = "app";
  table.schema = "archive";
  table.name = "items";
  table.columns = {{"archived_at", ValueType::String}};
  catalog.tables.push_back(table);
  table.schema = "public";
  table.columns = {{"current_id", ValueType::Integer}};
  catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "public", pg};
  const auto script = compile(pg,
      "SET search_path TO public, archive; "
      "SELECT current_id FROM items; "
      "BEGIN; SET LOCAL search_path TO archive, public; "
      "SAVEPOINT local_path; SET SESSION search_path TO public; "
      "SELECT current_id FROM items; ROLLBACK TO local_path; "
      "SELECT archived_at FROM items; COMMIT; SELECT current_id FROM items; "
      "CREATE SCHEMA custom; SET search_path TO custom; CREATE TABLE created_here (item_id integer); "
      "SELECT item_id FROM custom.created_here; RESET search_path; "
      "SELECT current_id FROM public.items;", {}, &catalog, names);
  success(*script);
  std::vector<std::string> schemas;
  for (const auto root : script->model.roots) {
    const auto &statement = script->model.at(root - 1);
    if (statement.kind == StatementKind::Select) {
      CHECK(statement.tables.front().definition);
      schemas.push_back(statement.tables.front().definition->schema);
    }
  }
  CHECK((schemas == std::vector<std::string>{"public", "public", "archive", "public", "custom", "public"}));
  CHECK(has(*compile(pg, "SET search_path TO archive, public; SELECT current_id FROM items;", {}, &catalog, names),
            DiagnosticCode::UnknownColumn));
  const auto uncertain = compile(pg, "SET search_path TO \"$user\", archive; SELECT current_id FROM items;", {}, &catalog, names);
  success(*uncertain);
  CHECK(!uncertain->model.queries.back().tables.front().definition->complete);
  LanguageOptions pg18;
  pg18.postgresMajor = 18;
  CHECK(has(*compile(pg, "SET search_path TO NULL;", pg18), DiagnosticCode::UnsupportedVersion));
  const auto resetAll = compile(pg,
      "SET search_path TO archive; BEGIN; RESET ALL; SELECT * FROM items; "
      "ROLLBACK; SELECT archived_at FROM items;", {}, &catalog, names);
  success(*resetAll);
  CHECK(resetAll->model.queries.at(3).context.postgresSearchPathUnknown);
  CHECK(resetAll->model.queries.back().tables.front().definition->schema == "archive");

  const auto localRole = compile(pg,
      "BEGIN; SAVEPOINT saved; SET LOCAL ROLE app_user; SELECT * FROM public.items; "
      "ROLLBACK TO saved; SELECT current_id FROM public.items; "
      "SET LOCAL SESSION AUTHORIZATION app_user; COMMIT; SELECT current_id FROM public.items;",
      {}, &catalog, names);
  success(*localRole);
  CHECK(!localRole->model.queries.at(3).tables.front().definition);
  CHECK(localRole->model.queries.at(5).tables.front().definition);
  CHECK(localRole->model.queries.back().tables.front().definition);

  LanguageOptions describe;
  describe.describeQueryOutput = true;
  const auto shown = compile(pg, "SHOW ALL;", describe);
  success(*shown);
  CHECK(shown->queryOutput && shown->queryOutput->columns.size() == 3);
  CHECK(shown->queryOutput->columns.at(2).name == "description");
  const auto zone = compile(pg, "SHOW TIME ZONE;", describe);
  success(*zone);
  CHECK(zone->queryOutput && zone->queryOutput->columns.front().name == "TimeZone");
  CHECK(!compile(pg, "SET TIME ZONE INTERVAL '3' DAY;")->ok());
  CHECK(!compile(pg, "SET statement_timeout TO 1 + 2;")->ok());
  CHECK(!compile(pg, "SET datestyle TO ISO, DEFAULT;")->ok());
  CHECK(has(*compile(pg, "SET temp_tablespaces TO NULL;", pg18), DiagnosticCode::UnsupportedVersion));
}

void scriptDeclarationContexts() {
  {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "", "visible_before_role", {{"id", ValueType::Integer}}});
    const NameResolutionContext names{"app", "", Dialect::MySQL};
    const auto session = compile(Dialect::MySQL,
        "SELECT id FROM visible_before_role; SET ROLE NONE; SELECT id FROM visible_before_role;",
        {}, &catalog, names);
    success(*session);
    CHECK(session->model[0].catalogChecked && !session->model[2].catalogChecked);
    const auto account = compile(Dialect::MySQL,
        "SET DEFAULT ROLE NONE TO user1; SELECT id FROM visible_before_role;",
        {}, &catalog, names);
    success(*account);
    CHECK(account->model[1].catalogChecked);
  }
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::SQLite}) {
    auto c=compile(dialect,"CREATE TABLE script_owned(id INTEGER,title VARCHAR(30)); SELECT id,title FROM script_owned;");success(*c);
    const auto &q=c->model.at(1);CHECK(q.catalogChecked);CHECK(q.expressions.at(q.projections[0].expression).binding.has_value());
    CHECK(has(*compile(dialect,"CREATE TABLE script_owned(id INTEGER);SELECT missing FROM script_owned;"),DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(dialect,"CREATE TABLE script_owned(id INTEGER);DROP TABLE script_owned;SELECT id FROM script_owned;"),DiagnosticCode::UnknownTable));
  }
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN title TEXT;ALTER TABLE script_owned RENAME COLUMN title TO renamed;SELECT renamed FROM script_owned;"));
  CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned DROP COLUMN id;SELECT id FROM script_owned;"),DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned AS SELECT 1 AS id;CREATE VIEW script_view AS SELECT id FROM script_owned;SELECT id FROM script_view;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned RENAME TO renamed_owned;SELECT id FROM renamed_owned;"));
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE IF NOT EXISTS script_owned(id INTEGER);SELECT missing FROM script_owned;"));
  MemoryCatalog absent;CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE IF NOT EXISTS script_owned(id INTEGER);SELECT missing FROM script_owned;",{},&absent),DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned ADD COLUMN id INTEGER;")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"CREATE TABLE script_owned(id INTEGER);ALTER TABLE script_owned DROP COLUMN missing;")->ok());
  auto separate=compile(Dialect::PostgreSQL,"SELECT id FROM script_owned;");success(*separate);CHECK(!separate->model[0].catalogChecked);
  CHECK(has(*compile(Dialect::PostgreSQL,"CREATE TABLE script_owned AS SELECT 1 AS id;CREATE VIEW script_view AS SELECT id FROM script_owned;SELECT missing FROM script_view;"),DiagnosticCode::UnknownColumn));
}

void filteredAggregates() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite}) {
    for(auto text:{"SELECT SUM(x) FILTER(WHERE x>1) FROM t;","SELECT COUNT(*) FILTER(WHERE x IS NOT NULL) OVER w FROM t WINDOW w AS(ORDER BY x);","SELECT SUM(SUM(x)) FILTER(WHERE SUM(x)>0) OVER() FROM t;"}) {
      auto c=compile(dialect,text);
      if(dialect==Dialect::PostgreSQL && std::string(text).find("WHERE SUM")!=std::string::npos){CHECK(!c->ok());continue;}
      success(*c);auto generated=generateSql(c->model,dialect);CHECK(generated.ok());success(*compile(dialect,generated.sql));
    }
    for(auto text:{"SELECT ROW_NUMBER() FILTER(WHERE x>0) OVER() FROM t;","SELECT ABS(x) FILTER(WHERE x>0) FROM t;","SELECT SUM(x) FILTER(WHERE MAX(x)>0) FROM t;","SELECT SUM(x) FILTER(WHERE ROW_NUMBER() OVER()>0) FROM t;","SELECT 1 FROM t WHERE SUM(x) FILTER(WHERE x>0)>1;"})CHECK(!compile(dialect,text)->ok());
  }
  CHECK(!compile(Dialect::PostgreSQL,"SELECT COUNT(*) FILTER(WHERE 1) FROM t;")->ok());
  success(*compile(Dialect::SQLite,"SELECT COUNT(*) FILTER(WHERE 1) FROM t;"));
  for(auto dialect:{Dialect::MySQL,Dialect::Oracle,Dialect::SQLServer})CHECK(!compile(dialect,"SELECT COUNT(*) FILTER(WHERE x>0) FROM t;")->ok());
}

void predicateAndScalarEnvironments() {
  for(auto dialect:{Dialect::SQLServer,Dialect::Oracle}) {
    const auto from=dialect==Dialect::Oracle?" FROM SYS.DUAL":"";
    CHECK(!compile(dialect,"SELECT 1=1"+std::string(from)+";")->ok());
    CHECK(!compile(dialect,"SELECT TRUE"+std::string(from)+";")->ok());
    CHECK(!compile(dialect,"SELECT 1"+std::string(from)+" WHERE NULL;")->ok());
    success(*compile(dialect,"SELECT CASE WHEN 1=1 THEN 1 ELSE 0 END"+std::string(from)+";"));
  }
  success(*compile(Dialect::PostgreSQL,"SELECT 1=1 WHERE NULL;"));
  CHECK(!compile(Dialect::SQLServer,"CREATE TABLE t(flag BIT);SELECT 1 FROM t WHERE flag;")->ok());
  success(*compile(Dialect::SQLServer,"CREATE TABLE t(flag BIT);SELECT flag FROM t WHERE flag=1;"));
  success(*compile(Dialect::SQLServer,"SELECT 1 FROM t WHERE CONTAINS(note,'hello');"));
  success(*compile(Dialect::Oracle,"SELECT 1 FROM t WHERE REGEXP_LIKE(note,'hello');"));
}

void conditionTypesAndQuotedRoutines() {
  for(auto dialect:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    auto sql=[&](std::string text){
      if(dialect==Dialect::Oracle && text.rfind("SELECT",0)==0) {
        auto where=text.find("WHERE");
        text.insert(where==std::string::npos?text.size()-1:where," FROM SYS.DUAL ");
      }
      return text;
    };
    for(auto text:{"SELECT 1 WHERE 1;","SELECT 1 WHERE 1=1 AND 2;","SELECT CASE WHEN 1 THEN 2 ELSE 3 END;","CREATE TABLE t(n INTEGER,CHECK(1));"})
      CHECK(has(*compile(dialect,sql(text)),DiagnosticCode::InvalidQueryShape));
    success(*compile(dialect,sql("SELECT 1 WHERE 1=1 AND 2=2;")));
    success(*compile(dialect,sql("SELECT CASE WHEN 1=1 THEN 2 ELSE 3 END;")));
  }
  success(*compile(Dialect::MySQL,"SELECT 1 WHERE 1;"));
  success(*compile(Dialect::SQLite,"SELECT 1 WHERE 1;"));
  success(*compile(Dialect::PostgreSQL,"SELECT 1 WHERE 'true';"));
  success(*compile(Dialect::PostgreSQL,"SELECT \"ROW_NUMBER\"(1,2);"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT row_number(1,2);")->ok());
}

void rowSecurityFlagsStayInTheScriptTransaction() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  TableDefinition table;
  table.name = "secured";
  table.columns = {{"id", ValueType::Integer}};
  table.rowSecurityDisabledKnown = true;
  catalog.tables.push_back(table);
  const NameResolutionContext names{"", "", pg};
  ScriptContext context(pg, &catalog, names);
  const auto apply = [&](std::string sql) {
    auto compilation = compile(pg, std::move(sql), {}, &context, names);
    success(*compilation);
    for (auto root : compilation->model.roots) CHECK(!context.observe(compilation->model, root));
    return compilation;
  };
  const auto disabled = [&] { return context.findTable(names, {"secured"})->rowSecurityDisabledKnown; };
  CHECK(disabled());
  apply("BEGIN;");
  auto enabled = apply("ALTER TABLE secured ENABLE ROW LEVEL SECURITY, FORCE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  CHECK(!generateSql(enabled->model, Dialect::Oracle).ok());
  const auto rendered = generateSql(enabled->model, pg);
  CHECK(rendered.ok() && rendered.sql.find("FORCE ROW LEVEL SECURITY") != std::string::npos);
  apply("ROLLBACK;");
  CHECK(disabled());
  apply("ALTER TABLE secured ENABLE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  apply("ALTER TABLE secured NO FORCE ROW LEVEL SECURITY;");
  CHECK(!disabled());
  apply("ALTER TABLE secured DISABLE ROW LEVEL SECURITY;");
  CHECK(disabled());
}

void tableLockStatements() {
  MemoryCatalog catalog;
  TableDefinition relation;
  relation.name = "records";
  relation.columns = {{"id", ValueType::Integer}};
  relation.kind = ObjectKind::View;
  catalog.tables.push_back(relation);
  const auto pg = Dialect::PostgreSQL;
  const auto ora = Dialect::Oracle;
  auto target = compile(pg, "LOCK TABLE ONLY records IN ROW SHARE MODE NOWAIT;", {}, &catalog);
  success(*target);
  const auto &query = target->model.front();
  CHECK(query.kind == StatementKind::LockTable && query.tableLock);
  CHECK(query.tableLock->mode == TableLockMode::RowShare && query.tableLock->nowait);
  CHECK(query.tableLock->targets.front().inheritance == TableInheritance::Only);
  CHECK(query.transactionEffect == TransactionEffect::PreservesTransaction);
  CHECK(dumpAST(*target).find("tableLock") != std::string::npos);
  CHECK(dumpModel(*target).find("ROW SHARE") != std::string::npos);
  CHECK(!generateSql(target->model, ora).ok());
  catalog.tables.front().name = "RECORDS";
  CHECK(has(*compile(ora, "LOCK TABLE records PARTITION (p1) IN SHARE MODE;", {}, &catalog),
            DiagnosticCode::InvalidQueryShape));
  catalog.tables.front().name = "records";
  catalog.tables.front().kind = ObjectKind::MaterializedView;
  CHECK(has(*compile(pg, "LOCK TABLE records;", {}, &catalog), DiagnosticCode::InvalidQueryShape));
}

void compoundFormattingPreservesSql() {
  const auto layout = [](Dialect dialect, const std::string &sql) {
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find('\n') != std::string::npos);
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    success(*compile(dialect, formatted.sql));
    return formatted.sql;
  };
  const auto view = layout(Dialect::MySQL,
      "ALTER ALGORITHM=UNDEFINED DEFINER=`report`@`localhost` SQL SECURITY DEFINER VIEW `report_v` AS "
      "SELECT CASE WHEN flag THEN REPLACE(title,'x','y') END AS `标题` FROM titles;");
  CHECK(view.find("`report`@`localhost`") != std::string::npos);
  CHECK(view.find("THEN REPLACE(title, 'x', 'y')") != std::string::npos);
  CHECK(view.find("END AS `标题`") != std::string::npos);
  const auto merge = layout(Dialect::PostgreSQL,
      "merge into t using s on t.id=s.id when matched then update set n=s.n "
      "when not matched then insert(id,n) values(s.id,s.n);");
  CHECK(merge.find("WHEN MATCHED THEN UPDATE SET") != std::string::npos);
  CHECK(merge.find("WHEN NOT MATCHED THEN INSERT") != std::string::npos);
  const auto insert = layout(Dialect::PostgreSQL,
      "insert into t(id,n) select id,n from s on conflict(id) do update set n=excluded.n returning id;");
  CHECK(insert.find("ON CONFLICT (id) DO UPDATE SET") != std::string::npos);
  CHECK(insert.find("RETURNING id") != std::string::npos);
}

void starRocksViewLayout() {
  constexpr auto dialect = Dialect::MySQL;
  const std::string sql = "CREATE MATERIALIZED VIEW app.day_view PARTITION BY date_trunc('month', sold_at) "
                          "DISTRIBUTED BY RANDOM BUCKETS 8 REFRESH ASYNC AS "
                          "SELECT sold_at FROM app.orders WHERE total > 0;";
  FormatOptions options;
  options.language.extension = SqlExtension::StarRocks;
  const auto program = compile(dialect, sql, options.language);
  success(*program);
  const auto &root = program->model.front();
  CHECK(root.source && root.ddl && root.ddl->object == ObjectKind::MaterializedView);
  CHECK(root.ddl->olap && root.ddl->olap->view);
  const auto &layout = *root.ddl->olap;
  CHECK(layout.buckets == 8 && layout.distribution == OlapDistribution::Random);
  CHECK(layout.view->partitionColumn == "sold_at" && layout.view->dateTruncUnit == "month");
  CHECK(layout.view->refresh == OlapRefreshMode::Async);
  const auto range = layout.view->partitionOrigin;
  CHECK(sql.substr(range.begin, range.end-range.begin) == "PARTITION BY date_trunc('month', sold_at)");
  CHECK(dumpModel(*program).find("\"refreshMode\":\"ASYNC\"") != std::string::npos);
  const auto pretty = formatSql(dialect, sql, {}, options);
  CHECK(pretty.ok() && pretty.syntaxSupported);
  success(*compile(dialect, pretty.sql, options.language));
  CHECK(formatSql(dialect, pretty.sql, {}, options).sql == pretty.sql);
  CHECK(!generateSql(program->model, Dialect::PostgreSQL).ok());
  for (auto ext : {SqlExtension::None, SqlExtension::Doris, SqlExtension::SelectDb}) {
    options.language.extension = ext;
    CHECK(has(*compile(dialect, sql, options.language), DiagnosticCode::UnsupportedSyntax));
  }
}

void olapViewDefinition() {
  constexpr auto dialect = Dialect::MySQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "daily", {}, true, true, ObjectKind::MaterializedView});
  catalog.tables.push_back({"app", "", "orders", {}});
  const NameResolutionContext names{"app", "", dialect};
  const std::string sql = "SHOW CREATE MATERIALIZED VIEW `app`.`daily`;";
  for (const auto extension : {SqlExtension::Doris, SqlExtension::SelectDb, SqlExtension::StarRocks}) {
    LanguageOptions language;
    language.extension = extension;
    const auto result = compile(dialect, sql, language, &catalog, names);
    success(*result);
    const auto &root = result->model.front();
    CHECK(root.kind == StatementKind::Inspect && root.inspection);
    CHECK(root.inspection->object == InspectionObject::MaterializedView);
    CHECK(root.inspection->target == (std::vector<std::string>{"app", "daily"}));
    CHECK(root.transactionEffect == TransactionEffect::PreservesTransaction);
    const auto &fields = root.tables.at(0).definition->columns;
    CHECK(fields.size() == 2 && fields[0].name == "Materialized View" && fields[1].name == "Create Materialized View");
    const auto printed = generateSql(result->model, DialectProfile{dialect, extension});
    CHECK(printed.ok() && printed.sql == sql);
    CHECK(!generateSql(result->model, dialect).ok());
    CHECK(!generateSql(result->model, DialectProfile{dialect, extension == SqlExtension::Doris
        ? SqlExtension::StarRocks : SqlExtension::Doris}).ok());
    FormatOptions options;
    options.language = language;
    const auto formatted = formatSql(dialect, sql, {}, options);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(dialect, formatted.sql, language, &catalog, names));
    const std::string drop = "DROP MATERIALIZED VIEW IF EXISTS `app`.`daily`;";
    const auto removal = compile(dialect, drop, language, &catalog, names);
    success(*removal);
    const auto &ddl = *removal->model.front().ddl;
    CHECK(ddl.object == ObjectKind::MaterializedView && ddl.ifExists && ddl.names.size() == 1);
    CHECK(ddl.name == root.inspection->target);
    CHECK(generateSql(removal->model, DialectProfile{dialect, extension}).sql == drop);
    CHECK(!generateSql(removal->model, dialect).ok());
    CHECK(!generateSql(removal->model, Dialect::PostgreSQL).ok());
    success(*compile(dialect, "DROP MATERIALIZED VIEW IF EXISTS absent", language, &catalog, names));
    CHECK(has(*compile(dialect, "DROP MATERIALIZED VIEW absent", language, &catalog, names), DiagnosticCode::UnknownTable));
    CHECK(has(*compile(dialect, "DROP MATERIALIZED VIEW IF EXISTS orders", language, &catalog, names),
              DiagnosticCode::InvalidQueryShape));
    const auto wrong = compile(dialect, "SHOW CREATE MATERIALIZED VIEW app.orders", language, &catalog, names);
    CHECK(has(*wrong, DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(dialect, "SHOW CREATE MATERIALIZED VIEW missing", language, &catalog, names),
              DiagnosticCode::UnknownTable));
    catalog.tables.back().kindKnown = false;
    success(*compile(dialect, "SHOW CREATE MATERIALIZED VIEW app.orders", language, &catalog, names));
    catalog.tables.back().kindKnown = true;
  }
  CHECK(has(*compile(dialect, sql), DiagnosticCode::UnsupportedSyntax));
}

void mysqlInspectionStatements() {
  const std::vector<std::string> statements = {
    "SHOW DATABASES LIKE 'app%';", "SHOW SCHEMAS WHERE `Database`='app';",
    "SHOW EXTENDED FULL TABLES IN app LIKE 'i%';",
    "SHOW FULL TABLES FROM app WHERE table_type='VIEW';",
    "SHOW COLUMNS FROM app.items;", "SHOW FULL FIELDS IN items FROM app WHERE field='id';",
    "SHOW EXTENDED INDEXES IN app.items WHERE non_unique=0;",
    "SHOW KEYS FROM items IN app;", "SHOW TABLE STATUS FROM app WHERE name='items';",
    "SHOW GLOBAL VARIABLES LIKE 'max_%';", "SHOW SESSION STATUS WHERE variable_name='Questions';",
    "SHOW FULL PROCESSLIST;", "SHOW CREATE DATABASE IF NOT EXISTS app;",
    "SHOW CREATE TABLE app.items;", "SHOW CREATE VIEW app.v;",
    "SHOW CREATE FUNCTION app.f;", "SHOW CREATE PROCEDURE app.p;",
    "SHOW CREATE TRIGGER app.tr;", "SHOW CREATE EVENT app.e;",
    "DESCRIBE app.items;", "DESC app.items id;", "DESCRIBE app.items 'id%';",
    "EXPLAIN app.items id;", "EXPLAIN app.items 'id%';"};
  for (const auto &text : statements) {
    auto result = compile(Dialect::MySQL, text); success(*result);
    CHECK(result->model[0].kind == StatementKind::Inspect);
    CHECK(result->model[0].inspection.has_value());
    CHECK(result->model[0].transactionEffect == TransactionEffect::PreservesTransaction);
    const auto sql = generateSql(result->model, Dialect::MySQL); CHECK(sql.ok());
    auto reparsed = compile(Dialect::MySQL, sql.sql); success(*reparsed);
    CHECK(generateSql(reparsed->model, Dialect::MySQL).sql == sql.sql);
    CHECK(dumpAST(*result).find("inspection") != std::string::npos);
    CHECK(dumpModel(*result).find("inspection") != std::string::npos);
    CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
    CHECK(!generateSql(result->model, Dialect::MariaDB).ok());
    auto formatted = formatSql(Dialect::MySQL, text); CHECK(formatted.ok());
    success(*compile(Dialect::MySQL, formatted.sql));
  }
  MemoryCatalog catalog;
  TableDefinition table; table.database="app"; table.name="items";
  table.columns={{"id", ValueType::Integer}}; catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "", Dialect::MySQL};
  success(*compile(Dialect::MySQL, "SHOW FULL COLUMNS FROM items WHERE field='id';", {}, &catalog, names));
  CHECK(has(*compile(Dialect::MySQL, "SHOW COLUMNS FROM missing;", {}, &catalog, names), DiagnosticCode::UnknownTable));
  CHECK(has(*compile(Dialect::MySQL, "SHOW COLUMNS FROM items WHERE missing=1;", {}, &catalog, names), DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::MySQL, "SHOW TABLES FROM app WHERE missing=1;"), DiagnosticCode::UnknownColumn));
  success(*compile(Dialect::MySQL, "SHOW TABLES WHERE Tables_in_unknown='x';"));
  CHECK(has(*compile(Dialect::MySQL, "SHOW TABLES FROM app WHERE COUNT(*)>1;"), DiagnosticCode::InvalidQueryShape));
  for (auto text : {"SHOW TABLES LIKE 1;", "SHOW TABLES LIKE 'x' WHERE a=1;",
                    "SHOW FULL DATABASES;", "SHOW GLOBAL TABLES;", "SHOW EXTENDED STATUS;",
                    "SHOW INDEX FROM app.items LIKE 'id';", "SHOW COLUMNS items;",
                    "SHOW CREATE DATABASE app.other;", "SHOW COLUMNS FROM app.items FROM other;",
                    "WITH x AS (SELECT 1) SHOW TABLES;", "SHOW TABLES junk;"})
    CHECK(!compile(Dialect::MySQL, text)->ok());
  success(*compile(Dialect::MySQL, "SHOW ENGINE INNODB STATUS;")); CHECK(formatSql(Dialect::MySQL, "SHOW ENGINE INNODB STATUS;").ok()); CHECK(has(*compile(Dialect::MySQL, "SHOW UNKNOWN_WIDGET;"), DiagnosticCode::UnsupportedSyntax));
  for (const auto *text : {"DESCRIBE SELECT 1;", "EXPLAIN FORMAT=JSON SELECT 1;", "EXPLAIN FOR CONNECTION 2;"}) {
    const auto result = compile(Dialect::MySQL, text);
    CHECK(result->ok() && result->statements.front().mysqlExplain.has_value());
  }
  auto view = table;
  view.kind = ObjectKind::View;
  view.name = "item_view";
  catalog.tables.push_back(view);
  CHECK(has(*compile(Dialect::MySQL,
      "ALTER TABLE items EXCHANGE PARTITION p0 WITH TABLE item_view;", {}, &catalog, names),
      DiagnosticCode::InvalidQueryShape));
  for (auto d : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLServer, Dialect::SQLite})
    CHECK(has(*compile(d, "SHOW TABLES;"), DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::MariaDB, "SHOW TABLES;"));
  success(*compile(Dialect::OceanBase, "SHOW COLUMNS FROM t;"));
  success(*compile(Dialect::OceanBase, "SHOW RECYCLEBIN;"));
  success(*compile(Dialect::OceanBase,
      "ALTER SEQUENCE `test`.`new_sequence` INCREMENT BY 1 MINVALUE 1 MAXVALUE 9223372036854775807 CACHE 20 NOCYCLE;"));
  auto recovered = compile(Dialect::MySQL, "SHOW TABLES LIKE 1; SELECT 2;");
  CHECK(!recovered->ok()); CHECK(recovered->model.empty());
  CHECK(recovered->statements.size() == 1);
  CHECK(recovered->statements[0].kind == StatementKind::Select);
}

void groupingSetsAndBoundedExpansion() {
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"a",ValueType::Integer},{"b",ValueType::Integer},{"c",ValueType::Integer}};table.primaryKeyKnown=true;table.primaryKey={"a"};catalog.tables.push_back(table);
  for(auto d:{Dialect::PostgreSQL,Dialect::Oracle,Dialect::SQLServer}) {
    for(auto group:{"GROUPING SETS ((a,b),(a),())","ROLLUP(a,b)","CUBE(a,b)","a,GROUPING SETS((b),())","ROLLUP((a,b),c)","()"}) {
      auto sql=std::string("SELECT COUNT(*) FROM t GROUP BY ")+group+";";
      auto result=compile(d,sql);success(*result);CHECK(!result->model[0].groupingSets.empty());
      auto generated=generateSql(result->model,d);CHECK(generated.ok());success(*compile(d,generated.sql));
      CHECK(dumpModel(*result).find("groupingSets")!=std::string::npos);
    }
  }
  auto result=compile(Dialect::PostgreSQL,"SELECT a,b,COUNT(*),GROUPING(a,b) FROM t GROUP BY CUBE(a,b);",{},&catalog);success(*result);CHECK(result->model[0].groupingSets.size()==4);
  result=compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY GROUPING SETS ((),());");success(*result);CHECK(result->model[0].groupingSets.size()==2);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT c FROM t GROUP BY GROUPING SETS((a),());",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT GROUPING(c) FROM t GROUP BY CUBE(a,b);",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT GROUPING(1);")->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT a FROM t GROUP BY ();",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT (a+1)*2,COUNT(*) FROM t GROUP BY (a+1)*2;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (SELECT 1);",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (a)=1;",{},&catalog));
  success(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY (a) IS NULL;",{},&catalog));
  result=compile(Dialect::MySQL,"SELECT a,b,COUNT(*),GROUPING(a,b) FROM t GROUP BY a,b WITH ROLLUP;",{},&catalog);success(*result);CHECK(result->model[0].groupingSets.size()==3);
  auto sql=generateSql(result->model,Dialect::MySQL);CHECK(sql.ok());CHECK(sql.sql.find("WITH ROLLUP")!=std::string::npos);success(*compile(Dialect::MySQL,sql.sql));
  CHECK(!compile(Dialect::SQLite,"SELECT COUNT(*) FROM t GROUP BY CUBE(a);")->ok());
  CHECK(has(*compile(Dialect::MySQL,"SELECT COUNT(*) FROM t GROUP BY GROUPING SETS((a),());"),DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::MySQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a);"),DiagnosticCode::UnsupportedSyntax));
  LanguageOptions small;small.limits.groupingSets=3;
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b);",small),DiagnosticCode::ResourceLimit));
  small.limits.groupingSets=256;small.limits.groupingReferences=3;
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b,c);",small),DiagnosticCode::ResourceLimit));
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT COUNT(*) FROM t GROUP BY CUBE(a,b,c,d,e,f,g,h,i);"),DiagnosticCode::ResourceLimit));
}

void postgresCopyJson() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions current;
  current.postgresMajor = 19;
  auto older = current;
  older.postgresMajor = 18;
  const std::string source = "copy (select 1 as id, 'json' as force_array) to stdout "
                             "with (format json, force_array, encoding 'UTF8', header false);";
  const auto parsed = compile(pg, source, current);
  success(*parsed);
  const auto &copy = *parsed->model.front().copy;
  CHECK(copy.format == CopyFormat::Json && copy.forceArray == true && copy.direction == CopyDirection::To);
  CHECK(parsed->model.front().source && copy.header == CopyHeader::Disabled && copy.encoding == "UTF8");
  CHECK(parsed->source.slice(copy.formatOrigin) == "json");
  CHECK(parsed->source.slice(copy.forceArrayOrigin) == "force_array");
  CHECK(dumpModel(*parsed).find("\"forceArray\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, pg);
  CHECK(generated.ok() && generated.sql.find("FORCE_ARRAY TRUE") != std::string::npos);
  success(*compile(pg, generated.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(pg, source, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("FORMAT JSON, FORCE_ARRAY") != std::string::npos);
  CHECK(formatted.sql.find("'json' AS force_array") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}, format).sql == formatted.sql);
  success(*compile(pg, formatted.sql, current));
  CHECK(convertSql(pg, pg, source).ok());
  CHECK(!convertSql(pg, Dialect::SQLServer, source).ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLServer).ok());
  const auto unavailable = compile(pg, source, older);
  CHECK(has(*unavailable, DiagnosticCode::UnsupportedVersion));
  CHECK(unavailable->source.slice(unavailable->diagnostics.front().range) == "json");
  auto yugabyte = current;
  yugabyte.extension = SqlExtension::YugabyteDb;
  CHECK(has(*compile(pg, source, yugabyte), DiagnosticCode::UnsupportedSyntax));
  ConversionOptions downgrade;
  downgrade.language = current;
  downgrade.targetLanguage = older;
  const auto rejected = convertSql(pg, pg, source, downgrade);
  CHECK(!rejected.ok() && rejected.sql.empty() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  CHECK(source.substr(rejected.diagnostics.front().range.begin, 4) == "json");

  const std::string noop = "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY FALSE);";
  const auto preserved = convertSql(pg, pg, noop);
  CHECK(preserved.ok() && preserved.sql.find("FORCE_ARRAY FALSE") != std::string::npos);
  const auto compatible = convertSql(pg, pg, noop, downgrade);
  CHECK(compatible.ok() && compatible.sql.find("FORCE_ARRAY") == std::string::npos && compatible.changes.size() == 1);
  CHECK(compatible.changes.front().kind == ConversionChangeKind::CopyOption);
  success(*compile(pg, compatible.sql, older));
  CHECK(has(*compile(pg, noop, older), DiagnosticCode::UnsupportedVersion));
  success(*compile(pg, "COPY t (id, label) TO STDOUT WITH (FORCE_ARRAY ON, FORMAT 'json');", current));
  success(*compile(pg, "COPY t FROM STDIN WITH (FORMAT CSV, FORCE_ARRAY FALSE);", current));
  success(*compile(pg, "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_QUOTE (id));", current));
  for (const auto *invalid : {
         "COPY t FROM STDIN WITH (FORMAT JSON);",
         "COPY t TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY);",
         "COPY t TO STDOUT WITH (FORMAT JSON, HEADER TRUE);",
         "COPY t TO STDOUT WITH (FORMAT JSON, FREEZE);",
         "COPY t TO STDOUT WITH (FORMAT JSON, DELIMITER ',');",
         "COPY t TO STDOUT WITH (FORMAT JSON, FORCE_ARRAY, FORCE_ARRAY FALSE);"})
    CHECK(has(*compile(pg, invalid, current), DiagnosticCode::InvalidQueryShape));
}

void postgresConflictSelect() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions language;
  language.postgresMajor = 19;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "events", {{"id", ValueType::Integer}, {"label", ValueType::String}}});
  const NameResolutionContext names{"app", "public", pg};
  const std::string head = "INSERT INTO events AS e(id,label) VALUES (1,'candidate') ";
  const auto source = head + "ON CONFLICT(id) DO SELECT FOR NO KEY UPDATE "
      "WHERE e.label <> excluded.label RETURNING WITH (OLD AS before,NEW AS after) before.label,after.label;";
  const auto parsed = compile(pg, source, language, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &arm = q.conflicts.front();
  CHECK(arm.action == ConflictClause::Action::Select && arm.selectLock == RowLockStrength::NoKeyUpdate);
  CHECK(arm.incomingTable && arm.where && arm.assignments.empty() && q.returning.size() == 2);
  const auto &predicate = q.expressions.at(arm.where);
  const auto excluded = q.expressions.at(predicate.operands.at(1)).binding;
  CHECK(excluded && excluded->table == *arm.incomingTable);
  CHECK(dumpModel(*parsed).find("\"selectLock\":\"NO KEY UPDATE\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, pg);
  CHECK(generated.ok() && generated.sql.find("DO SELECT FOR NO KEY UPDATE") != std::string::npos);
  success(*compile(pg, generated.sql, language, &catalog, names));
  const auto formatted = formatSql(pg, source, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("DO SELECT FOR NO KEY UPDATE") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql, language, &catalog, names));
  CHECK(convertSql(pg, pg, source).ok());
  CHECK(!convertSql(pg, Dialect::SQLite, source).ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLite).ok());
  auto old = language;
  old.postgresMajor = 18;
  const auto unsupported = compile(pg, source, old, &catalog, names);
  CHECK(has(*unsupported, DiagnosticCode::UnsupportedVersion));
  CHECK(unsupported->source.slice(unsupported->diagnostics.front().range) == "SELECT");
  ConversionOptions downgrade;
  downgrade.targetLanguage = old;
  CHECK(!convertSql(pg, pg, source, downgrade).ok());

  for (const auto *lock : {"", " FOR UPDATE", " FOR SHARE", " FOR KEY SHARE"}) {
    success(*compile(pg, head + "ON CONFLICT ON CONSTRAINT events_pkey DO SELECT" + lock +
                     " RETURNING id;", language, &catalog, names));
  }
  for (const auto *invalid : {"ON CONFLICT DO SELECT RETURNING id;", "ON CONFLICT(id) DO SELECT;",
                             "ON CONFLICT(id) DO SELECT WHERE 1 RETURNING id;"})
    CHECK(has(*compile(pg, head + invalid, language, &catalog, names), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(pg, head + "ON CONFLICT(id) DO SELECT FOR UPDATE NOWAIT RETURNING id;", language)->ok());
  CHECK(has(*compile(pg, head + "ON CONFLICT(id) DO SELECT RETURNING excluded.id;", language, &catalog, names),
            DiagnosticCode::UnknownColumn));
}

void dialectWindowModifiers() {
  struct Example {
    Dialect dialect;
    const char *expression;
    WindowNullTreatment mode;
    std::optional<WindowValuePosition> position;
  };
  using Mode = WindowNullTreatment;
  using Position = WindowValuePosition;
  const Example examples[] = {
    {Dialect::Oracle, "FIRST_VALUE(v IGNORE NULLS) OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LAST_VALUE(v RESPECT NULLS) OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::Oracle, "FIRST_VALUE(COALESCE(v,0) IGNORE NULLS) OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LAG(v) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::Oracle, "LEAD(v,0,-5) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::Oracle, "NTH_VALUE(v,2) FROM LAST IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, Position::Last},
    {Dialect::Oracle, "NTH_VALUE(v,2) FROM FIRST RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, Position::First},
    {Dialect::MySQL, "NTH_VALUE(v,2) FROM FIRST RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, Position::First},
    {Dialect::MySQL, "LAG(v,0) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::SQLServer, "FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
    {Dialect::SQLServer, "LAST_VALUE(v) RESPECT NULLS OVER (ORDER BY id)", Mode::Respect, {}},
    {Dialect::SQLServer, "LEAD(v,2) IGNORE NULLS OVER (ORDER BY id)", Mode::Ignore, {}},
  };
  for (const auto &example : examples) {
    const auto dialect = example.dialect;
    const auto sql = std::string("SELECT ") + example.expression + " FROM window_data";
    LanguageOptions language;
    language.sqlServerMajor = 16;
    const auto assertMode = [&](const Compilation &parsed) {
      success(parsed);
      const auto &window = projection(parsed);
      CHECK(window.extraOrEmpty().windowNullTreatment && window.extraOrEmpty().windowNullTreatment->mode == example.mode);
      CHECK(bool(window.extraOrEmpty().windowValuePosition) == bool(example.position));
      if (example.position) CHECK(window.extraOrEmpty().windowValuePosition->direction == *example.position);
      CHECK(!parsed.model.front().expressions.at(window.operands.front()).extraOrEmpty().windowNullTreatment);
    };
    const auto parsed = compile(dialect, sql, language);
    assertMode(*parsed);
    const auto native = generateSql(parsed->model, dialect);
    CHECK(native.ok());
    assertMode(*compile(dialect, native.sql, language));
    FormatOptions formatting;
    formatting.language = language;
    const auto format = formatSql(dialect, sql, {}, formatting);
    CHECK(format.ok() && format.syntaxSupported);
    CHECK(formatSql(dialect, format.sql, {}, formatting).sql == format.sql);
    assertMode(*compile(dialect, format.sql, language));
    ConversionOptions conversion;
    conversion.language = language;
    const auto same = convertSql(dialect, dialect, sql, conversion);
    CHECK(same.ok());
    assertMode(*compile(dialect, same.sql, language));
    if (dialect == Dialect::SQLServer) {
      language.sqlServerMajor = 15;
      CHECK(has(*compile(dialect, sql, language), DiagnosticCode::UnsupportedVersion));
    }
  }
  for (const auto *bad : {
         "SELECT LEAD(v,0) IGNORE NULLS OVER (ORDER BY id) FROM t",
         "SELECT LEAD(v,-1) RESPECT NULLS OVER (ORDER BY id) FROM t"})
    CHECK(has(*compile(Dialect::Oracle, bad), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::MySQL, "SELECT LAG(v) IGNORE NULLS OVER (ORDER BY id) FROM t"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::MySQL, "SELECT NTH_VALUE(v,2) FROM LAST OVER (ORDER BY id) FROM t"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(Dialect::SQLServer, "SELECT FIRST_VALUE(v) IGNORE NULLS OVER () FROM t"), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::Oracle, "SELECT FIRST_VALUE(v IGNORE NULLS) RESPECT NULLS OVER () FROM t")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT FIRST_VALUE(v IGNORE NULLS) FROM t")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT NTH_VALUE(v,2) IGNORE NULLS FROM LAST OVER () FROM t")->ok());
  LanguageOptions oceanbase;
  oceanbase.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(Dialect::Oracle, "SELECT LAG(v) IGNORE NULLS OVER (ORDER BY id) FROM t", oceanbase),
            DiagnosticCode::UnsupportedSyntax));
}

void postgresWindowNullTreatments() {
  constexpr auto postgres = Dialect::PostgreSQL;
  LanguageOptions current;
  current.postgresMajor = 19;
  auto older = current;
  older.postgresMajor = 18;
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *call : {
         "lead(v) ignore nulls over w",
         "lag(v, 1, -1) ignore nulls over (w rows unbounded preceding)",
         "first_value(v) ignore nulls over (w rows unbounded preceding exclude current row)",
         "last_value(v) respect nulls over w",
         "nth_value(v, 2) ignore nulls over w",
         "pg_catalog.\"lead\"(v) ignore nulls over w"}) {
    const auto sql = std::string("select ") + call +
        " from (values (1, 10), (2, null), (3, 30)) t(id,v) window w as (order by id)";
    const auto compiled = compile(postgres, sql, current);
    success(*compiled);
    const auto &window = projection(*compiled);
    CHECK(window.kind == ExprKind::Window && window.extraOrEmpty().windowNullTreatment);
    CHECK(window.extraOrEmpty().windowNullTreatment->mode == (sql.find("respect") == std::string::npos ?
          WindowNullTreatment::Ignore : WindowNullTreatment::Respect));
    CHECK(dumpAST(*compiled).find("\"windowNullTreatment\"") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"windowNullTreatment\"") != std::string::npos);
    const auto prior = compile(postgres, sql, older);
    CHECK(has(*prior, DiagnosticCode::UnsupportedVersion));
    const auto marker = prior->source.slice(prior->diagnostics.front().range);
    CHECK(marker == "ignore" || marker == "respect");
    const auto generated = generateSql(compiled->model, postgres);
    CHECK(generated.ok());
    const auto regenerated = compile(postgres, generated.sql, current);
    success(*regenerated);
    CHECK(projection(*regenerated).extraOrEmpty().windowNullTreatment->mode == window.extraOrEmpty().windowNullTreatment->mode);
    const auto formatted = formatSql(postgres, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(postgres, formatted.sql, {}, formatting).sql == formatted.sql);
    const auto formattedParsed = compile(postgres, formatted.sql, current);
    success(*formattedParsed);
    CHECK(projection(*formattedParsed).extraOrEmpty().windowNullTreatment->mode == window.extraOrEmpty().windowNullTreatment->mode);
    ConversionOptions conversion;
    conversion.language = current;
    CHECK(convertSql(postgres, postgres, sql, conversion).ok());
    conversion.targetLanguage = older;
    const auto downgraded = convertSql(postgres, postgres, sql, conversion);
    if (window.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Respect) {
      CHECK(downgraded.ok() && downgraded.sql.find("RESPECT NULLS") == std::string::npos);
      CHECK(std::any_of(downgraded.changes.begin(), downgraded.changes.end(), [](const auto &change) {
        return change.kind == ConversionChangeKind::WindowNullTreatment;
      }));
      success(*compile(postgres, downgraded.sql, older));
    } else {
      CHECK(!downgraded.ok() && downgraded.sql.empty() &&
            downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
      CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
      CHECK(!convertSql(postgres, Dialect::MySQL, sql, conversion).ok());
    }
  }
  CHECK(has(*compile(postgres, "select sum(1) ignore nulls over ()", current), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(postgres, "select row_number() respect nulls over ()", current), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(postgres, "select lead(1) ignore nulls", current)->ok());
  CHECK(!compile(postgres, "select nth_value(1,2) from first ignore nulls over ()", current)->ok());
  success(*compile(postgres, "select abs(1) respect", current));
  auto compatibility = current;
  compatibility.extension = SqlExtension::YugabyteDb;
  CHECK(has(*compile(postgres, "select lead(1) ignore nulls over ()", compatibility), DiagnosticCode::UnsupportedSyntax));
}

void postgresGroupingQuantifier() {
  constexpr auto pg = Dialect::PostgreSQL;
  const std::string input = "SELECT a AS category, b, COUNT(*) FROM (VALUES (1,2),(1,3)) t(a,b) "
      "GROUP BY DISTINCT GROUPING SETS ((category,b),(b,t.a),(1,b),(a,a),(),());";
  const auto compiled = compile(pg, input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.groupQuantifier && q.groupQuantifier->value == GroupingQuantifier::Distinct);
  CHECK(q.groupingSetMultiplicityResolved && q.groupingSets.size() == 3);
  CHECK(dumpAST(*compiled).find("\"groupQuantifier\":\"distinct\"") != std::string::npos);
  CHECK(q.groupingSets[0].size() == 2 && q.groupingSets[1].size() == 1 && q.groupingSets[2].empty());
  const auto generated = generateSql(compiled->model, pg);
  CHECK(generated.ok() && generated.sql.find("GROUP BY DISTINCT GROUPING SETS") != std::string::npos);
  success(*compile(pg, generated.sql));
  const auto formatted = formatSql(pg, input, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql));

  LanguageOptions older;
  older.postgresMajor = 13;
  const auto rejected = compile(pg, input, older);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "DISTINCT");
  ConversionOptions downgrade;
  downgrade.targetLanguage = older;
  const auto converted = convertSql(pg, pg, input, downgrade);
  CHECK(converted.ok());
  CHECK(converted.sql.find("GROUP BY DISTINCT") == std::string::npos);
  CHECK(std::any_of(converted.changes.begin(), converted.changes.end(), [](const auto &change) {
    return change.kind == ConversionChangeKind::GroupingQuantifier;
  }));
  success(*compile(pg, converted.sql, older));
  const auto sqlServer = convertSql(pg, Dialect::SQLServer,
      "SELECT a,b FROM (VALUES (1,2),(1,3)) t(a,b) GROUP BY DISTINCT GROUPING SETS ((a,b),(b,a),(a),(),());");
  CHECK(sqlServer.ok());
  const auto target = compile(Dialect::SQLServer, sqlServer.sql);
  success(*target);
  CHECK(target->model.front().groupingSets.size() == 3);

  auto unresolved = compile(pg, "SELECT a+1 FROM t GROUP BY DISTINCT GROUPING SETS ((a+1),(a+1));");
  success(*unresolved);
  CHECK(!unresolved->model.front().groupingSetMultiplicityResolved);
  CHECK(generateSql(unresolved->model, pg).ok());
  CHECK(!convertSql(pg, pg, "SELECT a+1 FROM t GROUP BY DISTINCT GROUPING SETS ((a+1),(a+1));", downgrade).ok());
  auto all = compile(pg, "SELECT a FROM (VALUES (1)) t(a) GROUP BY ALL GROUPING SETS ((a),(a));");
  success(*all);
  CHECK(all->model.front().groupingSetMultiplicityResolved && all->model.front().groupingSets.size() == 2);
  CHECK(all->model.front().groupQuantifier->value == GroupingQuantifier::All);
  CHECK(!compile(pg, "SELECT a FROM (VALUES (1)) t(a) GROUP BY ALL;")->ok());
}
