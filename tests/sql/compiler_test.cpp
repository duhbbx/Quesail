#include "compiler_test_common.hpp"

void mysqlVersionedRowLocks() {
  const auto dialect = Dialect::MySQL;
  LanguageOptions language;
  language.mySqlVersion = parseMySqlVersion("5.7.44");
  success(*compile(dialect, "SELECT id FROM jobs FOR UPDATE;", language));
  success(*compile(dialect, "SELECT id FROM jobs LOCK IN SHARE MODE;", language));
  for (const auto *clause : {"FOR SHARE", "FOR UPDATE OF jobs", "FOR UPDATE NOWAIT", "FOR UPDATE SKIP LOCKED"})
    CHECK(has(*compile(dialect, std::string("SELECT id FROM jobs ") + clause, language),
              DiagnosticCode::UnsupportedVersion));
  language.mySqlVersion = parseMySqlVersion("8.0.1");
  success(*compile(dialect, "SELECT id FROM jobs FOR SHARE OF jobs NOWAIT;", language));
}

void oceanBaseTableGroupContext() {
  for (const auto dialect : {Dialect::OceanBase, Dialect::Oracle}) {
    LanguageOptions language;
    if (dialect == Dialect::Oracle) language.extension = SqlExtension::OceanBaseOracle;
    language.oceanBaseVersion = parseEngineVersion("4.3.5.5");
    const std::string create = "CREATE TABLEGROUP billing_group SHARDING='NONE'; ";
    const std::string drop = "DROP TABLEGROUP billing_group; ";
    const std::string alter = "ALTER TABLEGROUP billing_group SHARDING='ADAPTIVE'; ";
    CHECK(checkSqlScript(dialect, create + alter + drop + create, language).ok());
    CHECK(checkSqlScript(dialect, alter, language).ok());
    CHECK(!checkSqlScript(dialect, create + drop + alter, language).ok());
    CHECK(!checkSqlScript(dialect, create + create, language).ok());
    language.oceanBaseVersion = parseEngineVersion("4.1.0");
    CHECK(has(*compile(dialect, create, language), DiagnosticCode::UnsupportedVersion));
    success(*compile(dialect, "CREATE TABLEGROUP billing_group;", language));
  }
  CHECK(checkSqlScript(Dialect::OceanBase,
      "CREATE TABLEGROUP GroupA; CREATE TABLEGROUP groupa; "
      "DROP TABLEGROUP GroupA; ALTER TABLEGROUP groupa SHARDING='NONE';").ok());
}

void invisibleColumnOrdinals() {
  for (const auto dialect : {Dialect::Oracle, Dialect::MySQL}) {
    const bool oracle = dialect == Dialect::Oracle;
    const std::string declarations = oracle ?
        "CREATE TABLE records (a NUMBER, b VARCHAR2(10) INVISIBLE, c NUMBER); "
        "ALTER TABLE records MODIFY (b VISIBLE); SELECT * FROM records;" :
        "CREATE TABLE records (a INT, b VARCHAR(10) INVISIBLE, c INT); "
        "ALTER TABLE records ALTER COLUMN b SET VISIBLE; SELECT * FROM records;";
    const auto compiled = compile(dialect, declarations);
    success(*compiled);
    const auto &query = compiled->model.queries.at(compiled->model.roots.back() - 1);
    const auto &columns = query.tables.at(0).definition->columns;
    CHECK(columns.size() == 3);
    CHECK(columns.at(0).name == (oracle ? "A" : "a"));
    CHECK(columns.at(1).name == (oracle ? "C" : "b"));
    CHECK(columns.at(2).name == (oracle ? "B" : "c"));
    CHECK(!columns.at(oracle ? 2 : 1).hidden);
    const auto generated = generateSql(compiled->model, dialect);
    CHECK(generated.ok());
    success(*compile(dialect, generated.sql));
  }
}
void phase21CrossDialectLosslessFormatting() {
  struct DialectCase {
    const char *label;
    Dialect dialect;
    SqlExtension extension;
    const char *sql;
    const char *mustPreserveLiteral;
    const char *mustPreserveComment;
  };
  const std::vector<DialectCase> cases{
      {"PostgreSQL", Dialect::PostgreSQL, SqlExtension::None,
       "WITH recent AS (SELECT id, email, status FROM customers WHERE city = '杭州' -- 城市过滤\n)"
       " SELECT r.id, CASE WHEN r.status = 1 THEN '正常' ELSE '停用' END AS state_label /* 注释 */"
       " FROM recent r JOIN orders o ON o.customer_id = r.id"
       " WHERE r.id IN (1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008) ORDER BY r.id DESC;",
       "'杭州'", "-- 城市过滤"},
      {"MySQL", Dialect::MySQL, SqlExtension::None,
       "SELECT u.id, CASE WHEN u.active = 1 THEN '启用' ELSE '禁用' END AS lbl"
       " FROM users u INNER JOIN profiles p ON p.user_id = u.id"
       " WHERE u.code IN ('A01', 'A02', 'A03', 'A04', 'A05', 'A06');",
       "'启用'", "CASE"},
      {"Oracle", Dialect::Oracle, SqlExtension::None,
       "SELECT e.employee_id, e.department_id, CASE WHEN e.salary > 100 THEN '高薪' ELSE '普通' END AS grade"
       " FROM employees e WHERE e.status IN ('A', 'B', 'C')"
       " CONNECT BY PRIOR e.employee_id = e.manager_id;",
       "'高薪'", "CONNECT"},
      {"SQLServer", Dialect::SQLServer, SqlExtension::None,
       "SELECT TOP (5) c.customer_id, CASE WHEN c.vip = 1 THEN N'贵宾' ELSE N'普通' END AS tier"
       " FROM dbo.customers c CROSS APPLY (SELECT TOP (1) o.order_id FROM dbo.orders o WHERE o.customer_id = c.customer_id ORDER BY o.order_id DESC) last_ord"
       " WHERE c.city IN ('北京', '上海', '深圳', '广州');",
       "N'贵宾'", "CROSS"},
      {"SQLite", Dialect::SQLite, SqlExtension::None,
       "WITH agg AS (SELECT user_id, COUNT(*) AS cnt FROM orders GROUP BY user_id)"
       " SELECT u.id, u.name, COALESCE(a.cnt, 0) AS total /* 订单数 */"
       " FROM users u LEFT JOIN agg a ON a.user_id = u.id WHERE u.id IN (1, 2, 3, 4);",
       "/* 订单数 */", "LEFT"},
      {"Dameng", Dialect::Oracle, SqlExtension::Dameng,
       "SELECT t.id, t.title FROM dm_docs t WHERE t.kind IN ('报告', '合同', '纪要')"
       " START WITH t.parent_id IS NULL CONNECT BY PRIOR t.id = t.parent_id;",
       "'报告'", "START"},
      {"ClickHouse", Dialect::MySQL, SqlExtension::ClickHouse,
       "SELECT e.id, CASE WHEN e.tenant_id = 1 THEN '测试' ELSE '其他' END AS kind FROM events AS e FINAL PREWHERE e.tenant_id = 2"
       " WHERE e.code IN ('click', 'view', '购买') SETTINGS max_threads = 4;",
       "'购买'", "SETTINGS"},
      {"DuckDB", Dialect::PostgreSQL, SqlExtension::DuckDb,
       "FROM customers SELECT customer_id, full_name, CASE WHEN active THEN '是' ELSE '否' END AS flag"
       " WHERE customer_id IN (10, 20, 30, 40);",
       "'是'", "CASE"},
  };

  FormatStyle leadingAligned = formatPreset("Readable");
  leadingAligned.commaPosition = CommaPosition::Leading;
  leadingAligned.alignAliases = true;
  leadingAligned.alignTrailingComments = true;

  FormatStyle narrowLower = formatPreset("Readable");
  narrowLower.keywordCase = KeywordCase::Lower;
  narrowLower.columnLimit = 60;

  const std::vector<FormatStyle> styles{
      formatPreset("Readable"),
      formatPreset("Compact"),
      formatPreset("Expanded"),
      leadingAligned,
      narrowLower,
  };

  for (const auto &tc : cases) {
    FormatOptions opts;
    opts.language.extension = tc.extension;
    const auto baseComp = compile(tc.dialect, tc.sql, opts.language);
    if (!baseComp || !baseComp->syntaxValid) {
      const std::string err = baseComp && !baseComp->diagnostics.empty() ? baseComp->diagnostics.front().message : "null";
      throw std::runtime_error(std::string(tc.label) + " syntaxValid failed: " + err);
    }

    for (std::size_t sIdx = 0; sIdx < styles.size(); ++sIdx) {
      const auto &st = styles[sIdx];
      const auto r1 = formatSql(tc.dialect, tc.sql, st, opts);
      CHECK(r1.ok());
      const auto r2 = formatSql(tc.dialect, r1.sql, st, opts);
      CHECK(r2.ok() && r2.sql == r1.sql);

      const auto fmtComp = compile(tc.dialect, r1.sql, opts.language);
      CHECK(fmtComp && fmtComp->syntaxValid);
      CHECK(fmtComp->model.roots.size() == baseComp->model.roots.size());
      if (!fmtComp->model.roots.empty() && !baseComp->model.roots.empty()) {
        const auto &bRoot = baseComp->model.queries.at(baseComp->model.roots.front() - 1);
        const auto &fRoot = fmtComp->model.queries.at(fmtComp->model.roots.front() - 1);
        CHECK(fRoot.projections.size() == bRoot.projections.size());
      }
      auto foldUp = [](std::string s) {
        for (char &ch : s)
          ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return s;
      };
      CHECK(r1.sql.find(tc.mustPreserveLiteral) != std::string::npos);
      CHECK(r1.sql.find(tc.mustPreserveComment) != std::string::npos ||
            foldUp(r1.sql).find(foldUp(tc.mustPreserveComment)) != std::string::npos);
    }
  }
}

void phase22DeterministicFuzzSuite() {
  struct SeedCase {
    Dialect dialect;
    SqlExtension extension;
    std::string sql;
  };
  const std::vector<SeedCase> seeds{
      {Dialect::PostgreSQL, SqlExtension::None,
       "WITH c AS (SELECT id, email FROM customers WHERE city = '杭州') "
       "SELECT c.id, CASE WHEN c.email LIKE '%a%' THEN 1 ELSE 0 END FROM c ORDER BY c.id LIMIT 10;"},
      {Dialect::PostgreSQL, SqlExtension::None,
       "SELECT a， b FROM t WHERE name ＝ ‘你好，世界’；"},
      {Dialect::MySQL, SqlExtension::None,
       "INSERT INTO users (id, name) VALUES (1, '张三'), (2, '李四') ON DUPLICATE KEY UPDATE name = VALUES(name);"},
      {Dialect::Oracle, SqlExtension::None,
       "DECLARE v_n NUMBER; BEGIN FOR r IN (SELECT employee_id FROM employees START WITH manager_id IS NULL CONNECT BY PRIOR employee_id = manager_id) LOOP v_n := r.employee_id; END LOOP; END;"},
      {Dialect::SQLServer, SqlExtension::None,
       "DECLARE @x INT = 1; SELECT TOP (5) u.id FROM dbo.users u CROSS APPLY (SELECT TOP (1) o.id FROM dbo.orders o WHERE o.user_id = u.id) a WHERE u.name LIKE N'%测试%';"},
      {Dialect::SQLite, SqlExtension::None,
       "UPDATE users SET name = 'ok' WHERE id IN (1, 2, 3) AND EXISTS (SELECT 1 FROM orders o WHERE o.user_id = users.id);"},
      {Dialect::MySQL, SqlExtension::ClickHouse,
       "SELECT e.id FROM events AS e FINAL PREWHERE e.tenant_id = 2 WHERE e.code IN ('a', 'b') SETTINGS max_threads = 2;"},
      {Dialect::PostgreSQL, SqlExtension::DuckDb,
       "FROM customers SELECT customer_id, COLUMNS('email|city') WHERE email LIKE '%@%' ORDER BY customer_id;"},
      {Dialect::Oracle, SqlExtension::Dameng,
       "CREATE SPATIAL INDEX idx_geo ON places (geom); SELECT id FROM places WHERE name LIKE '杭州%';"},
  };

  MemoryCatalog cat;
  cat.tables.push_back({"app", "public", "customers",
                        {{"customer_id", ValueType::Integer},
                         {"id", ValueType::Integer},
                         {"email", ValueType::String},
                         {"city", ValueType::String}},
                        true, true});
  cat.tables.push_back({"app", "public", "users",
                        {{"id", ValueType::Integer}, {"name", ValueType::String}}, true, true});

  std::mt19937 rng(0x51E5A11u);
  const std::vector<std::string> fullwidthInjections{
      "\xEF\xBC\x9B", "\xEF\xBC\x8C", "\xEF\xBC\x88", "\xEF\xBC\x89",
      "\xE2\x80\x98", "\xE2\x80\x99", "\xE2\x80\x9C", "\xE2\x80\x9D"};

  auto utf8Align = [](const std::string &s, std::size_t pos) {
    pos = std::min(pos, s.size());
    while (pos > 0 && (static_cast<unsigned char>(s[pos - 1]) & 0xC0u) == 0x80u &&
           pos < s.size() && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
      --pos;
    }
    return pos;
  };

  for (int iter = 0; iter < 320; ++iter) {
    const auto &seed = seeds[std::size_t(rng() % seeds.size())];
    std::string mutated = seed.sql;
    const int mode = iter % 5;
    if (mode == 0 && !mutated.empty()) {
      // Truncate at UTF-8 boundary (every 5th truncation also tests raw byte boundary)
      const std::size_t rawCut = rng() % mutated.size();
      const std::size_t cut = (iter % 25 == 0) ? rawCut : utf8Align(mutated, rawCut);
      mutated.resize(cut);
    } else if (mode == 1 && mutated.size() > 8) {
      // Delete a random middle slice
      const std::size_t a = utf8Align(mutated, rng() % (mutated.size() / 2));
      const std::size_t b = utf8Align(mutated, a + 1 + rng() % std::max<std::size_t>(1, mutated.size() - a - 1));
      if (a <= b && b <= mutated.size()) mutated.erase(a, b - a);
    } else if (mode == 2) {
      // Deep nested parentheses (depth 25)
      std::string deep;
      for (int d = 0; d < 25; ++d) deep += "(";
      deep += "SELECT 1";
      for (int d = 0; d < 25; ++d) deep += ")";
      mutated = deep + " " + mutated;
    } else if (mode == 3 && !mutated.empty()) {
      // Inject fullwidth / curly punctuation at random positions
      for (int k = 0; k < 3; ++k) {
        const std::size_t at = utf8Align(mutated, rng() % (mutated.size() + 1));
        mutated.insert(at, fullwidthInjections[std::size_t(rng() % fullwidthInjections.size())]);
      }
    } else {
      // Reverse or swap two whitespace-delimited chunks
      const auto sp1 = mutated.find(' ');
      const auto sp2 = (sp1 != std::string::npos) ? mutated.find(' ', sp1 + 1) : std::string::npos;
      if (sp1 != std::string::npos && sp2 != std::string::npos)
        std::reverse(mutated.begin() + static_cast<std::ptrdiff_t>(sp1),
                     mutated.begin() + static_cast<std::ptrdiff_t>(sp2));
    }

    LanguageOptions lang;
    lang.extension = seed.extension;
    lang.limits.sourceBytes = 64 * 1024;
    lang.limits.tokens = 8192;
    lang.limits.nodes = 8192;
    lang.limits.statements = 16;
    lang.limits.diagnostics = 32;

    const auto comp = compile(seed.dialect, mutated, lang, &cat, {"app", "public", seed.dialect});
    CHECK(comp != nullptr);
    for (const auto &d : comp->diagnostics)
      CHECK(d.range.begin <= d.range.end && d.range.end <= mutated.size());

    const std::size_t cursor = mutated.empty() ? 0 : utf8Align(mutated, rng() % (mutated.size() + 1));
    CompletionOptions cOpts;
    cOpts.language = lang;
    const auto cr = completeSql(seed.dialect, mutated, cursor, &cat, {"app", "public", seed.dialect}, cOpts);
    for (const auto &it : cr.items)
      CHECK(it.replacement.begin <= it.replacement.end && it.replacement.end <= mutated.size());

    FormatOptions fOpts;
    fOpts.language = lang;
    const auto fr = formatSql(seed.dialect, mutated, {}, fOpts);
    (void)fr;

    const auto chain = computeAstSelectionChain(seed.dialect, mutated, {cursor, cursor}, lang);
    for (const auto &sr : chain)
      CHECK(sr.begin <= sr.end && sr.end <= mutated.size());

    (void)convertFullwidthSqlPunctuation(
        seed.dialect, std::string_view(mutated).substr(0, cursor), "\xEF\xBC\x9B", lang);

    const auto qf = computeSqlQuickFixes(seed.dialect, mutated, *comp, &cat, {"app", "public", seed.dialect}, cursor);
    for (const auto &fix : qf)
      for (const auto &ed : fix.edits)
        CHECK(ed.range.begin <= ed.range.end && ed.range.end <= mutated.size());
  }
}

void phase23DialectTraitsAndExtSlotTests() {
  // DialectSyntaxTraits SSOT across representative dialects
  const auto pgTraits = dialectSyntaxTraits({Dialect::PostgreSQL, SqlExtension::None});
  CHECK(pgTraits.preferredStringLiteralQuote == '\'');
  CHECK(pgTraits.supportsIlike);
  CHECK(pgTraits.supportsSimilarTo);
  CHECK(pgTraits.supportsSqlJsonValueQuery);
  CHECK(!pgTraits.supportsPrewhere);

  const auto myTraits = dialectSyntaxTraits({Dialect::MySQL, SqlExtension::None});
  CHECK(myTraits.preferredStringLiteralQuote == '\'');
  CHECK(myTraits.supportsRegexp);
  CHECK(myTraits.supportsRlike);
  CHECK(!myTraits.supportsIlike);

  const auto chTraits = dialectSyntaxTraits({Dialect::MySQL, SqlExtension::ClickHouse});
  CHECK(chTraits.supportsPrewhere);
  CHECK(isPredicateClauseHead({Dialect::MySQL, SqlExtension::ClickHouse}, "PREWHERE"));
  CHECK(!isPredicateClauseHead({Dialect::MySQL, SqlExtension::None}, "PREWHERE"));

  const auto dmTraits = dialectSyntaxTraits({Dialect::Oracle, SqlExtension::Dameng});
  CHECK(dmTraits.supportsHierarchyClauses);
  CHECK(isPredicateClauseHead({Dialect::Oracle, SqlExtension::Dameng}, "START"));
  CHECK(isPredicateClauseHead({Dialect::Oracle, SqlExtension::Dameng}, "CONNECT"));
  CHECK(!isPredicateClauseHead({Dialect::PostgreSQL, SqlExtension::None}, "START"));

  const auto duckTraits = dialectSyntaxTraits({Dialect::PostgreSQL, SqlExtension::DuckDb});
  CHECK(!duckTraits.supportsSimilarTo);

  const auto accTraits = dialectSyntaxTraits({Dialect::Access, SqlExtension::None});
  CHECK(accTraits.preferredStringLiteralQuote == '"');
  const auto cbTraits = dialectSyntaxTraits({Dialect::CouchbaseSql, SqlExtension::None});
  CHECK(cbTraits.preferredStringLiteralQuote == '"');

  CHECK(isUniversalClauseBoundary("WHERE"));
  CHECK(isUniversalClauseBoundary("PREWHERE"));
  CHECK(isUniversalClauseBoundary("START"));
  CHECK(isUniversalClauseBoundary("CONNECT"));
  CHECK(!isUniversalClauseBoundary("USERS"));

  // DialectExtSlot COW & ExtDumper/ExtPrinter registry dispatch
  auto slot = DialectExtSlot::make<Phase17CustomPayload>(Phase17CustomPayload{"pg_custom", 42});
  CHECK(!slot.empty());
  CHECK(slot.is<Phase17CustomPayload>());
  auto copy = slot;
  if (auto *mut = copy.asMut<Phase17CustomPayload>()) {
    mut->weight = 99;
  }
  CHECK(slot.as<Phase17CustomPayload>()->weight == 42);
  CHECK(copy.as<Phase17CustomPayload>()->weight == 99);

  auto &reg = DialectRegistry::instance();
  reg.registerExtPayloadDumper("test.phase17.custom", [](const DialectExtSlot &s, std::ostream &os) {
    if (const auto *p = s.as<Phase17CustomPayload>()) {
      os << p->label << ":" << p->weight;
    }
  });
  reg.registerExtPayloadPrinter("test.phase17.custom", [](const DialectExtSlot &s, std::ostream &os) {
    if (const auto *p = s.as<Phase17CustomPayload>()) {
      os << "/* " << p->label << "=" << p->weight << " */";
    }
  });
  std::ostringstream dumpOut, printOut;
  CHECK(reg.dumpRegisteredExtSlot(copy, dumpOut));
  CHECK(dumpOut.str() == "pg_custom:99");
  CHECK(reg.printRegisteredExtSlot(slot, printOut));
  CHECK(printOut.str() == "/* pg_custom=42 */");

  // BasicDdl::dialectExts round-trip + approxBytes()
  ModelDdl ddl;
  CHECK(!ddl.hasExt<SapAseTableLock>());
  CHECK(!ddl.dialectExts);
  ddl.setExt(SapAseTableLock{SapAseLockScheme::DataRows, {0, 10}});
  CHECK(ddl.hasExt<SapAseTableLock>());
  CHECK(ddl.getExt<SapAseTableLock>()->scheme == SapAseLockScheme::DataRows);
  CHECK(ddl.dialectExts && ddl.dialectExts->approxBytes() >= sizeof(DialectExtSlot) + sizeof(SapAseTableLock));
  ModelDdl ddlCopy = ddl;
  ddlCopy.ensureExt<SapAseTableLock>().scheme = SapAseLockScheme::DataPages;
  CHECK(ddl.getExt<SapAseTableLock>()->scheme == SapAseLockScheme::DataRows);
  CHECK(ddlCopy.getExt<SapAseTableLock>()->scheme == SapAseLockScheme::DataPages);
  CHECK(ddl.eraseExt<SapAseTableLock>());
  CHECK(!ddl.hasExt<SapAseTableLock>());
}

int main() {
  const std::vector<std::pair<const char *, std::function<void()>>> tests = {
      {"SQL Server SELECT INTO creates a typed table", sqlServerSelectInto},
      {"SQL Server relation with omitted schema", sqlServerOmittedSchema},
      {"Configured section breaks and routine comments", configuredSectionBreaks},
      {"Preserve line boundaries in unfinished SELECT scripts", unfinishedSelectBoundaries},
      {"Single projections and client template spelling", clientTemplateLayout},
      {"Comments retain projection line boundaries across line endings", projectionCommentLineBoundaries},
      {"Select aliases and trailing comment alignment", projectionAliasAndCommentLayout},
      {"Oracle slash boundaries and end-of-line comments", oracleBatchAndCommentLayout},
      {"SQL Server batch separators with trailing comments", sqlServerBatchComments},
      {"Same-name base tables in different namespaces", sameNameJoinResolution},
      {"SQLite schema, table and alias case resolution", sqliteMixedCaseResolution},
      {"Oracle DUAL fallback and query-local aliases", oracleDualAndAliasShadowing},
      {"Wide CTE visibility, completion and depth budget", wideCteCompletionAndDepthBudget},
      {"PostgreSQL parameter tokens", postgresParameterTokens},
      {"PostgreSQL array bounds", postgresArrayBounds},
      {"editor syntax details and alias ranges", structuredEditorErrors},
      {"SQL Server IIF lowers to searched CASE", sqlServerConditionals},
      {"table comments and query hint round trips", tableCommentAndHintRoundTrips},
      {"dialects", dialects},
      {"Spark and GoogleSQL preserve native query semantics in IR", warehouseSqlFrontends},
      {"Spark lateral views bind generated columns with scoped types", sparkGenerators},
      {"Spark typed literals preserve widths, precision and source ranges", sparkTypedLiterals},
      {"Spark tuple generators retain typed and nullable columns", sparkTupleGenerators},
      {"Spark FROM functions bind explicit LATERAL inputs and ON conditions", sparkTableFunctions},
      {"Athena CTAS binds storage properties and preserves result schema", athenaCtas},
      {"Athena UNLOAD preserves a bound source query and storage properties", athenaUnload},
      {"Athena external tables preserve Hive types, storage and lexer mode", athenaExternalTables},
      {"Athena partition maintenance preserves operations and known keys", athenaPartitionMaintenance},
      {"Aurora DSQL indexes retain job output and optimistic row-read semantics", auroraDsqlIndexesAndReads},
      {"Aurora DSQL columns retain storage mode and physical numeric facets", auroraDsqlColumnStorageAndFacets},
      {"Aurora DSQL sequences and identity retain cache and ownership", auroraDsqlSequenceOptionsAndIdentity},
      {"Aurora DSQL constraint jobs retain pending validation in the catalog", auroraDsqlConstraintValidationJobs},
      {"Aurora DSQL scripts model snapshot timing and rejected transaction boundaries", auroraDsqlTransactionState},
      {"Couchbase SQL++ preserves JSON access, missing values and raw projections", couchbaseSqlJsonAndProjection},
      {"Couchbase SQL++ binds case-sensitive document paths and lateral inputs", couchbaseSqlDocumentScope},
      {"Couchbase SQL++ stages row and group variable scopes", couchbaseSqlGroupingScope},
      {"Couchbase SQL++ binds document insert expressions to their source row", couchbaseDocumentInserts},
      {"Couchbase SQL++ binds update iteration variables per assignment", couchbaseDocumentUpdates},
      {"Couchbase SQL++ scopes and collections overlay the script catalog", couchbaseCollectionCatalog},
      {"Couchbase SQL++ binds index keys, hints and collection-local identity", couchbaseIndexCatalog},
      {"Vitess preserves shard targets, query offsets and list binds", vitessRoutingAndBindParameters},
      {"Vitess VSchema keeps routing declarations and binds known columns", vitessVSchemaLifecycle},
      {"Vitess inspection output and VEXPLAIN modes preserve native behavior", vitessInspectionAndExplain},
      {"Vitess sequence allocation binds counts, placement and registered table type", vitessSequenceAllocation},
      {"Db2 for i binds SQL and system identifiers to the same script objects", db2iSystemAndSqlNames},
      {"Db2 for i binds relative record numbers and ordered library lookup", db2iRecordNumbersAndLibraryList},
      {"Db2 for i LABEL preserves heading and text bindings", db2iLabelMetadata},
      {"Db2 for z/OS physical storage structure and canonical names", db2zStorageProfile},
      {"Db2 for z/OS table space allocation and range partitions", db2zTableSpaceProfile},
      {"Db2 for z/OS table placement is separate from SQL schema binding", db2zTablePlacement},
      {"MariaDB Oracle mode lexical and set operator semantics", mariaDbOracleQueryProfile},
      {"MariaDB Oracle mode declares native storage types", mariaDbOracleDeclaredTypes},
      {"Babelfish preserves percent row limits and native plan settings", babelfishQueryProfile},
      {"Babelfish applies rowversion configuration at native batch boundaries", babelfishBatchContext},
      {"SAP ASE preserves quote modes, pagination, isolation and table locking", sapAseProfile},
      {"SAP ASE SELECT INTO binds native types in the script catalog", sapAseSelectIntoAndTypes},
      {"SAP IQ preserves native type facets, dbspaces and cardinality", sapIqTypesAndStorage},
      {"SAP IQ indexes bind keys and preserve method-specific options", sapIqIndexDescriptor},
      {"Yellowbrick CTAS binds distribution, storage types and advisory constraints", yellowbrickTableLayout},
      {"Yellowbrick partition AST and IR retain temporal ranges and hash buckets", yellowbrickPartitionLayout},
      {"GoogleSQL UNNEST preserves value bindings and zero-based offsets", googleSqlValueSources},
      {"Spanner, Redshift and Snowflake preserve native syntax in IR", cloudSqlFrontends},
      {"Snowflake time travel and clones preserve snapshots and bound result shape", snowflakeTimeTravelModel},
      {"Impala, Dremio and Databend preserve storage layout and expression binding", lakehouseSqlFrontends},
      {"Kylin, SAP HANA and Phoenix preserve pagination, mutations and storage in IR", enterpriseSqlFrontends},
      {"Informix, Vertica, Teradata and Exasol preserve pagination and tables in IR", mppAndInformixFrontends},
      {"QuestDB, InfluxDB 3 and CnosDB preserve time and schema semantics in IR", timeSeriesSqlFrontends},
      {"CnosDB database options and altered schema survive lowering", cnosDbDatabaseAndSchemaModel},
      {"CnosDB inspection binds targets and native result columns", cnosDbInspectionModel},
      {"QuestDB temporal joins preserve timestamp overrides, typed keys and tolerance", questDbTimeJoinModel},
      {"TDengine and IoTDB preserve windows, table roles and TTL in IR", telemetrySqlFrontends},
      {"Cloudberry, RisingWave and Materialize retain DDL semantics in IR", streamingSqlFrontends},
      {"Greenplum CTAS and append-optimized storage preserve physical and catalog semantics", greenplumPhysicalTableModel},
      {"Ignite 2 cache options and Ignite 3 keys lower to IR", igniteSqlFrontends},
      {"MySQL table and index order with semicolons in comments", mysqlIndexScriptOrder},
      {"TiDB view output and local join alias scopes", tidbViewAliasScopes},
      {"SQL Server formatting retains CTE and table hint ownership", sqlServerHintFormatting},
      {"Oracle package formatting aligns nested branches and initialization", oracleNestedPackageFormatting},
      {"MySQL long union formatting preserves every source token", mysqlLongUnionFormatting},
      {"Access and InterSystems preserve native query semantics in IR", accessAndInterSystemsFrontends},
      {"HSQLDB and Derby preserve column types, identity and CTAS mode in IR", embeddedJavaFrontends},
      {"YashanDB storage and KWDB time-series layout survive AST lowering", domesticSqlFrontends},
      {"Distributed table placement and partition rules survive lowering", shardSqlFrontends},
      {"SingleStore physical keys and series time survive lowering", singleStoreSqlFrontend},
      {"Hologres table properties retain typed column modes", hologresTableOptions},
      {"MonetDB merge table keys and partition bounds survive lowering", monetDbMergeTableModel},
      {"MonetDB schema selection survives transaction rollback and binds tables", monetDbSchemaSelection},
      {"MonetDB index kind, uniqueness spelling and table access reach the model", monetDbIndexAndAccessModel},
      {"MonetDB Unicode values and quoted names retain their source and bindings", monetDbUnicodeTokens},
      {"Firebolt table layout, index lifecycles and cloning are modeled", fireboltPhysicalTableModel},
      {"Firebolt Core preserves advisory keys and CTAS projection names", fireboltCoreCatalogModel},
      {"Synapse physical layout and informational keys are modeled", synapseDedicatedTableModel},
      {"Fabric Warehouse storage, desugared DDL and collation stay in its profile", fabricWarehouseStorageModel},
      {"Fabric Warehouse query order and QUALIFY aliases retain source and IR binding", fabricWarehouseQueryModel},
      {"EDB settings are transactional and change native types and null behavior", edbCompatibilityModel},
      {"EDB exponent range, identifier and routine parameters remain bound", edbLexicalRoutineModel},
      {"EDB binds transactional synonyms and redacts database link credentials", edbSynonymAndDatabaseLinkModel},
      {"EDB binds hierarchy parent, root and level expressions within each query", edbHierarchicalQueryModel},
      {"H2 compatibility modes preserve literal, temporal and sequence semantics", h2CompatibilityModel},
      {"MySQL NDB binds engine options and distinguishes physical index prefixes", mysqlNdbStorageModel},
      {"Drill workspace scopes, file names and metadata filters are modeled", drillWorkspaceAndFilesModel},
      {"Drill quote options affect script lexing, formatting and resumed sessions", drillQuoteModesFollowTheScript},
      {"ClickHouse array lambda scopes, type shapes and formatting", clickHouseArrayLambdas},
      {"ClickHouse scalar WITH aliases retain lexical origin and scope", clickHouseScalarScopes},
      {"ClickHouse merge keeps pattern arguments separate from physical tables", clickHouseMergeSources},
      {"Drill file macro schema types and source ranges reach the model", drillFileTableRetainsInlineTypes},
      {"CrateDB sharding, object paths and index options are modeled", crateDbTableModel},
      {"CrateDB object fields, projected arrays and the effective key policy reach the model", crateDbObjectExpressionModel},
      {"YDB parameters and table layout retain their types", ydbTableAndParameterModel},
      {"YDB secondary indexes and view hints persist across DDL", ydbIndexesThroughScriptContext},
      {"GBase table placement, logging and fragment predicates survive lowering", gBaseSqlFrontends},
      {"IoTDB tree paths, aligned schema and script types survive lowering", ioTDbTreeFrontend},
      {"XuguDB and GBase 8c preserve partition and distribution clauses", xuguAndGBase8cFrontends},
      {"GoldenDB and Manticore retain global indexes and full-text options", goldenDbAndManticoreFrontends},
      {"Transwarp table storage, secondary indexes and partition types survive lowering", transwarpSqlFrontends},
      {"Doltgres history and IvorySQL session modes survive lowering", doltgresAndIvorySqlFrontends},
      {"SUNDB placement and OSCAR tablespace settings survive lowering", sunDbAndOscarFrontends},
      {"Vastbase typed columns and HighGo schema selection survive lowering", vastbaseAndHighGoFrontends},
      {"HighGo binds TEXT array parameters and checks legacy DDL", highGoLegacyCompatibility},
      {"Flink streaming table attributes survive lowering", flinkFrontend},
      {"Cassandra and Scylla preserve CQL primary keys, TTL and read controls", cqlFrontends},
      {"CQL keyspace state shadows stale catalog relations and resolves USE", cqlKeyspaceCatalogModel},
      {"Pinot query settings apply to one request and reach the model", pinotRequestOptionsModel},
      {"Pinot table types, column roles and physical table names are modeled", pinotTableModel},
      {"SQL Anywhere paging keeps one-based positions, scoped types and cursor intent", sqlAnywherePagingAndScopeModel},
      {"ksqlDB retains Kafka source columns and window timing in the IR", ksqlStreamWindowModel},
      {"CUBRID serial values, paging and query hints reach the model", cubridSerialAndQueryModel},
      {"CUBRID collection types, comparison and query constructors reach the model", cubridCollectionModel},
      {"Druid ingestion retains overwrite intervals and script datasource columns", druidIngestionModel},
      {"CQL secondary index IR preserves selectors and Scylla local partition keys", cqlIndexModel},
      {"SQL Server hierarchyid methods parse, retain exact types and emit natively", sqlServerHierarchyId},
      {"SQL Server XML scalar methods retain XQuery literals and precise result types", sqlServerXmlScalars},
      {"SQL Server typed XML retains its collection and document facet", sqlServerTypedXml},
      {"SQL Server XML nodes exposes a context column to correlated methods", sqlServerXmlNodes},
      {"SQL Server XML mutations preserve the writable target and DML literal", sqlServerXmlMutations},
      {"MariaDB sequence expressions retain names, result types and evaluation order", mariaDbSequenceValues},
      {"MariaDB sequence DDL preserves typed bounds, storage and restart", mariaDbSequenceDdl},
      {"MariaDB anchored routine types keep native record scope and invisible fields", mariaDbRoutineAnchors},
      {"MariaDB Oracle-mode routines lower scoped cursor rows and conditions", mariaDbOracleRoutineScope},
      {"MySQL-family routine SET preserves ordered local assignments and native defaults", mySqlOrderedRoutineSet},
      {"Datetime zone operators preserve dialect precedence, result type and generation", timeZoneOperators},
      {"openGauss time-zone operators follow native compatibility mode and coercions", openGaussTimeZones},
      {"H2 time-zone operators preserve full zone operands, precision and version semantics", h2TimeZones},
      {"MySQL CONVERT distinguishes types and character sets", mySqlConversions},
      {"MySQL UTC casts preserve literal offsets, precision and TIMESTAMP operands", mySqlUtcCast},
      {"DuckDB and YugabyteDB time zone expressions keep native overload differences", compatibleTimeZones},
      {"Routine statement binding shares immutable scopes without changing local resolution", sharedRoutineBindings},
      {"Routine scope lookup preserves shadowing, batch declarations and implicit variables", routineScopeLookupPrecedence},
      {"MariaDB explicit row definitions expose field types and round trip", mariaDbExplicitRowShapes},
      {"Embedded SQL local bindings survive temporary macro scopes", embeddedSqlLocalBindingsSurviveMacroScope},
      {"MariaDB sequence storage facts follow declaration scope and conditional DDL", mariaDbSequenceContextTypes},
      {"visible columns follow each dialect's ordering rules", invisibleColumnOrdinals},
      {"Db2 frontend preserves native identifiers and read semantics", db2Frontend},
      {"Teradata SAMPLE binds strata and preserves SAMPLEID output type", teradataSampleModel},
      {"Teradata CTAS retains its source, columns, indexes and statistics policy", teradataCtasModel},
      {"HyperSQL preserves system-time periods, history bounds and parameter types", hsqlDbSystemTimeModel},
      {"Vertica projection DDL binds storage properties and the anchor scope", verticaProjectionModel},
      {"Db2 BUSINESS_TIME retains period columns and infers typed write bounds", db2BusinessTimeModel},
      {"PostgreSQL generated columns preserve storage and expression constraints", postgresVirtualGeneratedColumns},
      {"PostgreSQL only permits DEFAULT writes into verified generated columns", postgresGeneratedWrites},
      {"PostgreSQL ALTER generation expressions bind against the updated table", postgresAlterGenerationExpression},
      {"Db2 special registers retain session and datetime types", db2SpecialRegisters},
      {"Db2 session schema writes update only the relation namespace", db2SetSchema},
      {"Db2 SQL paths remain independent of the table namespace", db2RoutinePath},
      {"Oracle direct DELETE binds the target and read source separately", oracleDirectDelete},
      {"Set operators enforce engine versions, typing and precedence", versionedSetOperators},
      {"Db2 isolation tracks requested statement and session scopes", db2IsolationSettings},
      {"Derby MERGE binds write targets and table function source columns", derbyMergeModel},
      {"Derby triggers bind transition rows and preserve native definitions", derbyTriggerScopes},
      {"Informix preserves database and server qualifiers without local catalog contamination", informixQualifiedRelations},
      {"Informix database selection changes verified script scope", informixDatabaseSessions},
      {"Exasol preference terms bind to row sources and retain native order", exasolSkylineModel},
      {"Exasol hierarchy keeps native query ranges, cycle mode and bound output", exasolHierarchyModel},
      {"Exasol LOCAL aliases stay scoped, keep types and resolve forward references", exasolLocalAliasModel},
      {"Trino and PrestoSQL preserve row field names, positions and type facets", trinoRowFields},
      {"HyperSQL period predicates preserve operand shape, types and origin", hsqlDbPeriodPredicates},
      {"Derby cursor read modes and isolation retain a typed source clause", derbyCursorClauses},
      {"MariaDB RETURNING binds the write target and respects version limits", mariaDbReturning},
      {"H2 EXPLAIN retains the planned statement and execution mode", h2Explain},
      {"YugabyteDB table primary key and split bound metadata", yugabyteTableLayout},
      {"YugabyteDB EXPLAIN preserves distributed options and native plan identifiers", yugabyteExplainProfiles},
      {"YugabyteDB row locks retain alias and conflict policies", yugabyteRowLockProfiles},
      {"YugabyteDB builtin output descriptors follow the selected server release", yugabyteBuiltinRowTypes},
      {"PostgreSQL composite field selection preserves column and record scope", postgresCompositeFields},
      {"PostgreSQL user types participate in field analysis, enum checks and savepoint scope", postgresDeclaredTypeContext},
      {"H2 range and unnest row sources retain native column types and scope", h2RowFunctions},
      {"H2 typed tables expose declared column types", h2TypedTableSources},
      {"Doris wildcard replacements retain new output types and names", dorisWildcardReplacement},
      {"SQL Server full-text predicate targets, diagnostics and round trips", sqlServerFullTextPredicates},
      {"SQL Server statistics maintenance uses typed options and regenerates", sqlServerUpdateStatistics},
      {"SQL Server statistics DDL and filtered columns", sqlServerStatisticsDdl},
      {"PostgreSQL extended statistics syntax and IR round-trip", postgresStatistics},
      {"precedence", precedence},
      {"mysql", mysql},
      {"MySQL binary, introduced literals and JSON path operators", mySqlLiteralsAndJsonPaths},
      {"MySQL VALUES ROW and bounded recursive CTEs", mySqlValuesRowAndRecursiveLimit},
      {"MySQL JSON_VALUE return types and fallback policies", mysqlJsonValue},
      {"Oracle UPDATE qualifiers and explicit transactions", oracleQualifiedUpdateAndTransactions},
      {"Oracle session settings and schema resolution", oracleSessionSettings},
      {"Oracle flashback snapshots and version columns are typed", oracleFlashbackQueries},
      {"Oracle guarded DDL checks release updates and keeps guard semantics", oracleExistenceGuards},
      {"Oracle routine existence guards preserve signatures and implicit commits", oracleRoutineExistenceGuards},
      {"Oracle routine compilation preserves settings and invalidates affected signatures", oracleRoutineCompilation},
      {"MySQL index access classes preserve FULLTEXT parsers and spatial key constraints", mySqlSpecialIndexes},
      {"MySQL and MariaDB ALTER TABLE algorithms and locks retain effective native controls", mysqlOnlineAlterDirectives},
      {"TiDB version policy validates online ALTER algorithms as native assertions", tiDbOnlineAlterAssertions},
      {"TiDB partial indexes retain predicates, table scope and release boundaries", tiDbPartialIndexes},
      {"TiDB TTL preserves typed table retention and runtime effects", tiDbTableTtl},
      {"TiDB index options and native catalog output retain comments and visibility", tiDbIndexCatalogOptions},
      {"MySQL-family index changes preserve keys, guards, and each engine's input shape", mysqlFamilyAlterIndexes},
      {"MySQL-family script indexes follow scoped DDL and preserve guarded definitions", mysqlIndexScriptContext},
      {"MySQL-family functional index keys preserve syntax, binding, and native conversion", mysqlFunctionalIndexKeys},
      {"MySQL-family index visibility carries native spelling and version policy", mysqlIndexVisibility},
      {"MySQL and MariaDB MATCH AGAINST preserves native search modes and validates known columns", mySqlFullTextSearches},
      {"TiDB historical reads keep their own timestamp and catalog context", tiDbHistoricalQueries},
      {"TiDB EXPLAIN retains format, execution and connection semantics", tiDbExplainQueries},
      {"TiDB index advisor preserves its native options and embedded SQL", tiDbIndexAdvisorCommands},
      {"Oracle 23ai grouping aliases preserve input-column precedence and legacy conversion", oracleGroupingAliases},
      {"Oracle 26ai grouping positions respect session state and preserve grouping constants", oracleGroupingPositions},
      {"Oracle GROUP BY ALL derives whole eligible SELECT expressions", oracleGroupingAll},
      {"Oracle grouped wildcards expand verified slots without adding invisible fields", oracleGroupedWildcards},
      {"SQL Server STRING_AGG keeps ordering and bounded Unicode return type", sqlServerOrderedStringAgg},
      {"SQL Server analytic percentiles bind ordered values and window partitions", sqlServerExactPercentiles},
      {"SQL Server approximate percentiles bind fractions, ordering and versioned return types", sqlServerApproximatePercentiles},
      {"TiDB historical transaction scope tracks script and physical reads", tiDbHistoricalTransactions},
      {"SQL Server ranked full-text row sources expose KEY and RANK", sqlServerRankedFullTextRows},
      {"MySQL and TiDB JSON membership preserves predicate precedence", mysqlJsonMembership},
      {"PostgreSQL SQL/JSON queries bind PASSING and infer the result", postgresSqlJsonQuery},
      {"PostgreSQL IS JSON predicate and version", postgresJsonPredicates},
      {"PostgreSQL JSON operators retain overloads, precedence and bind types", postgresJsonOperators},
      {"PostgreSQL JSON_TABLE handles lateral type and column scope", postgresJsonTableSources},
      {"MySQL locking read AST, model, formatting and printing", mysqlLockingReads},
      {"PostgreSQL locking read AST, model, formatting and printing", postgresLockingReads},
      {"Oracle pagination count and percentage preserve expression scope", oraclePaginationExpressions},
      {"Oracle locking read AST, model, formatting and printing", oracleLockingReads},
      {"Oracle hierarchical queries preserve clause order, bindings and pseudocolumns", oracleHierarchyQueries},
      {"SQLite UPSERT branches preserve order, index targets and excluded row scopes", sqliteUpsertArms},
      {"SQLite join precedence, CROSS order, and USING columns follow native semantics", sqliteNativeJoinPrecedence},
      {"MariaDB, TiDB and OceanBase locking read round trips", mysqlCompatibleLockingReads},
      {"OceanBase table groups track case, versions and script declarations", oceanBaseTableGroupContext},
      {"MySQL row-lock clauses follow the exact server version", mysqlVersionedRowLocks},
      {"PostgreSQL DISTINCT ON keys, alias binding and generation", postgresDistinctOn},
      {"PostgreSQL RETURNING row aliases retain types, nullability, and whole rows", postgresReturningRows},
      {"PostgreSQL identity overrides and conflict operator classes round-trip", postgresIdentityOverridesAndInference},
      {"MySQL versioned partition comments are isolated DDL clauses", mysqlVersionedPartitionComments},
      {"MySQL partition definitions retain tuple bounds and comments", mysqlPartitionLayouts},
      {"SQL Server table-valued functions and APPLY", sqlServerTableFunctions},
      {"SQL Server FOR JSON and XML preserve serialized output shape", sqlServerSerializedOutput},
      {"postgresql", postgres},
      {"oracle", oracle},
      {"sqlserver", sqlserver},
      {"sqlite", sqlite},
      {"scope and catalog", scopes},
      {"vendor profiles carry native syntax and resolved types into IR", compatibleProductFrontends},
      {"TiDB native grammar, escape bytes and default expressions",tidbNativeGrammarEdges},
      {"TiDB historical DDL recovery is separate from live table binding", tiDbRecovery},
      {"MySQL-family native function spacing and IGNORE_SPACE",mysqlNativeFunctionSpacing},
      {"ALL quantifier normalization and native aggregate signatures",explicitFunctionAll},
      {"Oracle anonymous inline view binding and generation",oracleAnonymousInlineViews},
      {"SQLite predicate precedence and asymmetric BETWEEN bounds",sqlitePredicatePrecedence},
      {"SQL Server DDL grammar and generation boundaries",sqlServerDdlBoundaries},
      {"SQL Server filtered-index shapes and DISTINCT predicate",sqlServerFilteredIndexes},
      {"SQL Server 2025 JSON grouping aggregates", sqlServerJsonAggregates},
      {"Dialect feature policies and owning model profile", dialectFeatureProfiles},
      {"openGauss mode preserves native arithmetic and empty-string semantics", openGaussProfileAndCompatibility},
      {"openGauss upsert binds incoming values and guards mode and version", openGaussUpsert},
      {"Oracle SQL macros bind table and column-name descriptors", oracleSqlMacroDescriptors},
      {"CTE lexical scopes resolve shadowing within each dialect", cteLexicalScopes},
      {"long CTE chains reuse types bound by earlier queries", longCteTypeDependencies},
      {"MySQL expanded SELECT depth only counts referenced query blocks", mySqlExpandedSelectNesting},
      {"openGauss JSON operators preserve the available native overloads", openGaussJsonOperatorCapabilities},
      {"Oracle package specifications publish table and scalar SQL macros", oraclePackageSqlMacros},
      {"CockroachDB UPSERT retains primary-key and result-set semantics", cockroachNativeUpsert},
      {"CockroachDB historical reads inherit a statement-wide timestamp and defer current metadata", cockroachHistoricalReads},
      {"CockroachDB historical transaction modes bind the script snapshot until the transaction ends", cockroachSnapshotTransactions},
      {"CockroachDB EXPLAIN modes carry an exact executable plan description", cockroachExplainModes},
      {"native builtin variants follow the product, catalog schema and operand types", cockroachNativeBuiltinProfiles},
      {"openGauss database creation carries a typed compatibility option", openGaussDatabaseProperties},
      {"SQL Server structured JSON constructors and result types",sqlServerJsonConstructors},
      {"SQL Server structured CONVERT/TRY conversions and type binding",sqlServerConversions},
      {"PostgreSQL bare projection keywords and named-type literals",postgresProjectionKeywords},
      {"PostgreSQL column, function, type and relation name contexts",postgresIdentifierContexts},
      {"PostgreSQL pagination expressions, binding and primary grammar",postgresPaginationExpressions},
      {"SQLite pagination expressions, comma order and isolated scope",sqlitePaginationExpressions},
      {"PostgreSQL named relation column aliases and key metadata", postgresRelationColumnAliases},
      {"PostgreSQL 16+ anonymous derived-table binding and generation",postgresAnonymousDerivedTables},
      {"PostgreSQL non-associative operators and restricted BETWEEN bounds",postgresNonAssociativeExpressions},
      {"Oracle 19c literal/arithmetic row limiting and explicit scope",oraclePaginationLiterals},
      {"SQL Server assignment/string aliases and boolean-word identifiers",sqlServerProjectionAliases},
      {"SQL Server arithmetic row limits and TOP token boundaries",sqlServerPaginationExpressions},
      {"SQLite GLOB predicates, nullability and target boundaries",sqliteGlobPredicates},
      {"TiDB closed column types, constraints and generated-column rules",tidbDdlProductionBoundaries},
      {"SQL Server keyword roles, value keywords and batch boundaries",sqlServerKeywordContexts},
      {"PostgreSQL zero-column tables and server-chosen index names",postgresqlOptionalDdlNames},
      {"MySQL-family regex predicate structure and boundaries",mysqlRegexpGrammar},
      {"MySQL-family DELETE targets, aliases and modifier productions",mysqlDeleteProductions},
      {"MySQL-family window argument productions and routine-local binding",mysqlWindowArgumentProductions},
      {"MySQL-family temporal grammar and intrinsic types",mysqlTemporalGrammar},
      {"upstream grammar rejection and dialect boundaries",upstreamGrammarBoundaries},
      {"explicit LIKE ESCAPE syntax and generation",explicitLikeEscape},
      {"sqlite empty IN and compact null predicates", sqliteEmptyInAndNullTests},
      {"source and recovery", sourceAndRecovery},
      {"limits and long chains", limits},
      {"ownership and parallelism", ownershipAndParallelism},
      {"nested queries and CASE", nestedQueriesAndCases},
      {"correlated scope and model ownership", correlatedScopeAndOwnership},
      {"inferred shape budgets", inferredShapeBudgets},
      {"DML statements and ownership", dmlStatementsAndOwnership},
      {"DML dialect extensions", dmlDialectExtensions},
      {"DML binding and errors", dmlBindingAndErrors},
      {"JOIN trees and merged columns", joinTreesAndMergedColumns},
      {"subquery predicates and limits", subqueryPredicatesAndLimits},
      {"routine calls and catalog validation",
       routineCallsAndCatalogValidation},
      {"DDL core and owning model", ddlCoreAndOwningModel},
      {"DDL dialect cases", ddlDialectCases},
      {"DDL boundaries and transaction effects", ddlBoundariesAndEffects},
      {"DDL validation and literal modes", ddlValidationAndLiteralModes},
      {"canonical SQL round trips", canonicalSqlRoundTrips},
      {"generation safety and budgets", generationSafetyAndBudgets},
      {"set operations and output scopes",setOperationsAndOutputScopes},
      {"duplicate assignments",duplicateAssignmentsRespectDialectRules},
      {"NULL-safe and pattern predicates",nullSafeAndPatternPredicates},
      {"positional and DISTINCT order scopes",positionalAndDistinctOrderScopes},
      {"grouped column semantics",groupedColumnSemantics},
      {"PostgreSQL source structure",postgresqlSourceStructure},
      {"named windows and semantic rules",namedWindowsAndSemanticRules},
      {"SQL Server 2022 named windows resolve components and inline for older targets", sqlServerNamedWindows},
      {"windows and dialect diagnostics",windowsAndDialectDiagnostics},
      {"cross-dialect clause semantics", crossDialectClauseSemantics},
      {"window exclusions and typed frames",windowExclusionsAndTypedFrames},
      {"source-preserving formatting",sourcePreservingFormatting},
      {"MERGE statements and branch scopes",mergeStatementsAndBranchScopes},
      {"script declaration context",scriptDeclarationContexts},
      {"PostgreSQL ordered transactional search_path", postgresSearchPathContexts},
      {"filtered aggregate semantics",filteredAggregates},
      {"predicate/scalar environments",predicateAndScalarEnvironments},
      {"condition types and quoted routines",conditionTypesAndQuotedRoutines},
      {"output aliases and clause scopes",outputAliasScopes},
      {"operator catalog and resolved routine facts",operatorCatalogAndRoutineFacts},
      {"MySQL view and PostgreSQL merge/insert formatting", compoundFormattingPreservesSql},
      {"StarRocks materialized view layout", starRocksViewLayout},
      {"OLAP materialized view definitions",olapViewDefinition},
      {"MySQL typed inspection statements",mysqlInspectionStatements},
      {"PostgreSQL and Oracle table lock model",tableLockStatements},
      {"Dameng spatial and bitmap indexes preserve their kind", damengSpecialIndexModel},
      {"Dameng STORAGE clause in CREATE TABLE and CREATE INDEX", damengStorageClauseModel},
      {"DDL maintenance actions round-trip through the IR", alterTableMaintenanceModel},
      {"PostgreSQL inheritance lists lower with source ranges and typed inherited columns", postgresTableInheritance},
      {"PostgreSQL bulk tablespace move retains its owner filters and lock mode", postgresBulkTablespaceMove},
      {"InnoDB tablespaces retain numeric storage options and undo state", mySqlInnoDbTablespaces},
      {"SQL Server TOP preserves percent and scalar expressions in SELECT and DML", sqlServerTopExpressions},
      {"SQL Server partition switch retains target, expressions and locking", sqlServerPartitionSwitchModel},
      {"SQL Server partition definitions retain data placement and boundaries", sqlServerPartitionDdlModel},
      {"SQL Server table placement and partition lookup retain native semantics", sqlServerTablePlacementAndLookup},
      {"MySQL table encoding changes preserve default and conversion semantics", mysqlTableStorageModel},
      {"PostgreSQL row security flags and transaction scope",rowSecurityFlagsStayInTheScriptTransaction},
      {"grouping sets and bounded expansion",groupingSetsAndBoundedExpansion},
      {"PostgreSQL grouping quantifiers normalize bound duplicates and support safe downgrade", postgresGroupingQuantifier},
      {"PostgreSQL 19 conflict selection binds incoming rows and preserves row locks", postgresConflictSelect},
      {"Spanner change stream readers preserve parameter types and native row shapes", spannerChangeReadModel},
      {"Spanner PostgreSQL change streams preserve tracking modes and typed options", spannerChangeStreamModel},
      {"PostgreSQL 19 window NULL treatment preserves named frames and checks target versions", postgresWindowNullTreatments},
      {"PostgreSQL 19 COPY JSON retains stream options and gates target versions", postgresCopyJson},
      {"Oracle, MySQL and SQL Server window modifiers use their own syntax and version policy", dialectWindowModifiers},
      {"ClickHouse time-series fill and interpolation preserve AST, model and format", clickHouseTimeSeriesFill},
      {"H2 keyed MERGE lowering and native generation", h2KeyedMerge},
      {"DuckDB COLUMNS selectors expand known fields with native ordering", duckDbColumnsSelectors},
      {"DuckDB list lambdas bind case-sensitive lexical parameters", duckDbListLambdas},
      {"DuckDB wildcard modifiers preserve expansion and binding order",duckDbWildcardModifiers},
      {"formatting configuration",formattingConfiguration},
      {"OceanBase table options and configurable alignment",formattingOceanBaseDdlOptions},
      {"Spanner views preserve declared security modes and source ranges", spannerViewSecurityModel},
      {"Spanner views retain binding-based dependencies across catalog layers", spannerViewDependencyModel},
      {"formatting keeps column length and precision with their type", formattingTypeModifiers},
      {"PostgreSQL routine bodies and parenthesized expressions format without losing block structure", postgresqlRoutineBodyAndParenthesisFormatting},
      {"PostgreSQL routine utility statements and materialized-view storage options parse", postgresqlRoutineUtilityAndMaterializedViewStorage},
      {"Redshift SUPER row sources retain correlation and typed outputs", redshiftSuperRowSourceModel},
      {"Redshift SUPER settings preserve attribute spelling and transaction scope", redshiftSuperSessionSettings},
      {"SQL outline and original source ranges",sourceOutlineNavigatesNestedSql},
      {"EDB public package types bind to external routine records and cursors", edbPublicPackageTypeBindings},
      {"SQLite JSON row sources bind visible and hidden fields", sqliteJsonRowSources},
      {"unified lexical rules parity across client and compiler lexers", unifiedLexerRulesParity},
      {"Phase 2 IR slimming and grouped dialect payload hooks", phase2IrSlimmingAndPayloads},
      {"Phase 3 three-layer parser recovery and multi-diagnostics", phase3ParserRecoveryAndMultiDiagnostics},
      {"Phase 17 type-erased DialectExtSlot, registry and mixins", phase17DialectExtRegistryAndMixins},
      {"Phase 21 cross-dialect lossless formatting and idempotence", phase21CrossDialectLosslessFormatting},
      {"Phase 22 deterministic compiler, completion, formatter and QuickFix fuzz suite", phase22DeterministicFuzzSuite},
      {"Phase 23 DialectSyntaxTraits SSOT and DialectExtSlot registry", phase23DialectTraitsAndExtSlotTests},
      {"malformed inputs", malformedInputs}};
  int failed = 0;
  for (const auto &test : tests) {
    try {
      test.second();
      std::cout << "PASS " << test.first << '\n';
    } catch (const std::exception &error) {
      ++failed;
      std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
    }
  }
  return failed ? 1 : 0;
}
