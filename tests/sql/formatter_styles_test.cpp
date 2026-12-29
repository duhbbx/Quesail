#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>

using namespace quesail::sql;
using namespace quesail::sql::compiler;

namespace {

void checkPresetMatrixAndIdempotency() {
  const auto &presets = formatPresets();
  assert(presets.size() == 8);
  const std::string querySql =
      "select u.id, u.name as user_name, count(o.id) as order_cnt "
      "from users u left join orders o on o.user_id = u.id "
      "where u.active = 1 and u.score >= 10 "
      "group by u.id, u.name order by order_cnt desc;";
  const std::string ddlSql =
      "create table items(id integer primary key, name varchar(80) not null, price decimal(10,2) default 0);";
  const std::string commentSql =
      "select a, b -- keep this comment\nfrom t where a = 1 and b = 2;";

  for (const auto &p : presets) {
    const FormatStyle st = formatPreset(p.id);
    // Strict parse/dump round-trip
    const std::string dumped = dumpFormatStyle(st);
    const FormatStyle reparsed = parseFormatStyle(dumped);
    assert(dumpFormatStyle(reparsed) == dumped);

    for (const auto &sql : {querySql, ddlSql, commentSql}) {
      const auto r1 = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, sql, st);
      assert(r1.ok);
      assert(!r1.sql.empty());
      const auto r2 = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r1.sql, st);
      assert(r2.ok);
      if (r2.sql != r1.sql) {
        std::cerr << "Idempotency failed for preset " << p.id << ":\n--- R1 ---\n"
                  << r1.sql << "\n--- R2 ---\n" << r2.sql << "\n";
        assert(false);
      }
    }
    const auto rc = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, commentSql, st);
    assert(rc.sql.find("-- keep this comment") != std::string::npos);
  }
  // OneLine collapses simple query to single line, preserves line comment safety
  const auto ol = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, querySql, formatPreset("OneLine"));
  assert(ol.ok && ol.sql.find('\n') == std::string::npos);
  const auto olCmt = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, commentSql, formatPreset("OneLine"));
  assert(olCmt.ok && olCmt.sql.find("-- keep this comment\n") != std::string::npos);
}

void checkPreviouslyUnwiredOptions() {
  // 1. alignAliases
  {
    FormatStyle st;
    st.selectList = ListLayout::Vertical;
    st.alignAliases = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a as short_a, very_long_col as b from t;", st);
    assert(r.ok);
    const auto p1 = r.sql.find("AS short_a");
    const auto p2 = r.sql.find("AS b");
    assert(p1 != std::string::npos && p2 != std::string::npos);
    const auto col1 = p1 - (r.sql.rfind('\n', p1) == std::string::npos ? 0 : r.sql.rfind('\n', p1) + 1);
    const auto col2 = p2 - (r.sql.rfind('\n', p2) == std::string::npos ? 0 : r.sql.rfind('\n', p2) + 1);
    assert(col1 == col2);
  }
  // 2. alignTrailingComments
  {
    FormatStyle st;
    st.selectList = ListLayout::Vertical;
    st.alignTrailingComments = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a, -- c1\nvery_long_name -- c2\nfrom t;", st);
    assert(r.ok);
    const auto p1 = r.sql.find("-- c1");
    const auto p2 = r.sql.find("-- c2");
    assert(p1 != std::string::npos && p2 != std::string::npos);
    const auto col1 = p1 - (r.sql.rfind('\n', p1) == std::string::npos ? 0 : r.sql.rfind('\n', p1) + 1);
    const auto col2 = p2 - (r.sql.rfind('\n', p2) == std::string::npos ? 0 : r.sql.rfind('\n', p2) + 1);
    assert(col1 == col2);
  }
  // 3. assignmentAlignment (Equals & EqualsAndValues)
  {
    FormatStyle st;
    st.updateAssignments = ListLayout::Vertical;
    st.assignmentAlignment = AssignmentAlignment::Equals;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "update t set a = 1, long_col = 222 where id = 1;", st);
    assert(r.ok);
    const auto e1 = r.sql.find("= 1");
    const auto e2 = r.sql.find("= 222");
    assert(e1 != std::string::npos && e2 != std::string::npos);
    const auto c1 = e1 - (r.sql.rfind('\n', e1) == std::string::npos ? 0 : r.sql.rfind('\n', e1) + 1);
    const auto c2 = e2 - (r.sql.rfind('\n', e2) == std::string::npos ? 0 : r.sql.rfind('\n', e2) + 1);
    assert(c1 == c2);

    st.assignmentAlignment = AssignmentAlignment::EqualsAndValues;
    const auto rv = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "update t set a = 1, long_col = 222 where id = 1;", st);
    assert(rv.ok && rv.sql.find("=   1") != std::string::npos);
  }
  // 4. continuationIndentWidth & tabWidth
  {
    FormatStyle st;
    st.continuationIndentWidth = 6;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1 and b = 2;", st);
    assert(r.ok && r.sql.find("\n      AND b = 2") != std::string::npos);

    FormatStyle tabSt;
    tabSt.useTabs = true;
    tabSt.tabWidth = 4;
    tabSt.continuationIndentWidth = 4;
    const auto rt = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1 and b = 2;", tabSt);
    assert(rt.ok && rt.sql.find("\n\tAND b = 2") != std::string::npos);
  }
  // 5. insertColumns, valuesRows, routineParameters, functionArguments
  {
    FormatStyle st;
    st.insertColumns = ListLayout::Vertical;
    st.valuesRows = ListLayout::Vertical;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "insert into t(a, b, c) values(1, 2, 3), (4, 5, 6);", st);
    assert(r.ok && r.sql.find("a,\n") != std::string::npos &&
           r.sql.find("(1, 2, 3),\n") != std::string::npos &&
           r.sql.find("(4, 5, 6)") != std::string::npos);

    FormatStyle rf;
    rf.functionArguments = ListLayout::Vertical;
    const auto rfRes = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select coalesce(a, b, c) from t;", rf);
    assert(rfRes.ok && rfRes.sql.find("a,\n") != std::string::npos);

    FormatStyle rp;
    rp.routineParameters = ListLayout::Vertical;
    const auto rpRes = cst::formatSqlPreferred(
        Dialect::PostgreSQL, "create function f(a int, b text) returns int language sql as $$ select 1 $$;", rp);
    assert(rpRes.ok() && (rpRes.sql.find("a int,\n") != std::string::npos ||
                          rpRes.sql.find("a INT,\n") != std::string::npos));
  }
}

void checkNewStyleOptions() {
  // 1. Capitalize, functionCase, dataTypeCase, identifierCase (quoted preserved!)
  {
    FormatStyle st;
    st.keywordCase = KeywordCase::Capitalize;
    st.functionCase = KeywordCase::Lower;
    st.dataTypeCase = KeywordCase::Upper;
    st.identifierCase = KeywordCase::Lower;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "SELECT COUNT(UserCol), \"MixedCase\", CAST(X AS varchar(20)) FROM MyTable;",
        st);
    assert(r.ok);
    assert(r.sql.find("Select") != std::string::npos);
    assert(r.sql.find("count(") != std::string::npos);
    assert(r.sql.find("usercol") != std::string::npos);
    assert(r.sql.find("\"MixedCase\"") != std::string::npos);
    assert(r.sql.find("VARCHAR(20)") != std::string::npos);
    assert(r.sql.find("From mytable") != std::string::npos);
  }
  // 2. RiverRight alignment (auto & explicit riverWidth)
  {
    FormatStyle st = formatPreset("River");
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1 order by a;", st);
    assert(r.ok && r.sql.find("  FROM t") != std::string::npos);
    assert(r.sql.find(" WHERE a = 1") != std::string::npos);

    st.riverWidth = 10;
    const auto rw = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t;", st);
    assert(rw.ok && rw.sql.find("    SELECT a") != std::string::npos);
  }
  // 3. ClauseBodyStyle::NewLineIndented
  {
    FormatStyle st;
    st.clauseBodyStyle = ClauseBodyStyle::NewLineIndented;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1;", st);
    assert(r.ok && r.sql.find("SELECT\n  a\nFROM\n  t\nWHERE\n  a = 1;") != std::string::npos);
  }
  // 4. BooleanOperatorPosition::Trailing
  {
    FormatStyle st;
    st.booleanOperatorPosition = BooleanOperatorPosition::Trailing;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1 and b = 2;", st);
    assert(r.ok && r.sql.find("AND\n  b = 2") != std::string::npos);
  }
  // 5. breakBeforeJoinOn & indentJoin
  {
    FormatStyle st;
    st.indentJoin = true;
    st.breakBeforeJoinOn = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t left join s on s.id = t.id;", st);
    assert(r.ok && r.sql.find("\n  LEFT JOIN s\n  ON s.id = t.id") != std::string::npos);
  }
  // 6. breakBeforeSetOperator & blankLinesAroundSetOperator
  {
    FormatStyle st;
    st.blankLinesAroundSetOperator = 1;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select 1 union all select 2;", st);
    assert(r.ok && r.sql.find("SELECT 1\n\nUNION ALL\n\nSELECT 2;") != std::string::npos);
    st.breakBeforeSetOperator = false;
    st.blankLinesAroundSetOperator = 0;
    const auto r2 = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select 1 union select 2;", st);
    assert(r2.ok && r2.sql.find("SELECT 1 UNION") != std::string::npos);
  }
  // 7. alignDdlColumns
  {
    FormatStyle st;
    st.alignDdlColumns = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "create table t(id int not null, very_long_col varchar(20) default 'x');", st);
    assert(r.ok);
    const auto t1 = r.sql.find("INT");
    const auto t2 = r.sql.find("VARCHAR(20)");
    assert(t1 != std::string::npos && t2 != std::string::npos);
    const auto c1 = t1 - (r.sql.rfind('\n', t1) == std::string::npos ? 0 : r.sql.rfind('\n', t1) + 1);
    const auto c2 = t2 - (r.sql.rfind('\n', t2) == std::string::npos ? 0 : r.sql.rfind('\n', t2) + 1);
    assert(c1 == c2);
  }
  // 8. shortStatementSingleLineLimit
  {
    FormatStyle st;
    st.shortStatementSingleLineLimit = 40;
    const auto shortRes = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select a from t where a = 1;", st);
    assert(shortRes.ok && shortRes.sql == "SELECT a FROM t WHERE a = 1;");
    const auto longRes = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "select very_long_column_one, very_long_column_two from very_long_table where id = 1;",
        st);
    assert(longRes.ok && longRes.sql.find('\n') != std::string::npos);
  }
  // 9. spaceBeforeFunctionParen, breakAfterOpeningParen, breakBeforeClosingParen
  {
    FormatStyle st;
    st.spaceBeforeFunctionParen = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select count(id) from t;", st);
    assert(r.ok && r.sql.find("count (id)") != std::string::npos);

    FormatStyle bp;
    bp.breakAfterOpeningParen = true;
    bp.breakBeforeClosingParen = true;
    const auto rb = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select coalesce(a, b) from t;", bp);
    assert(rb.ok && (rb.sql.find("COALESCE(\n") != std::string::npos ||
                     rb.sql.find("coalesce(\n") != std::string::npos) &&
           (rb.sql.find("\n)") != std::string::npos ||
            rb.sql.find("\n  )") != std::string::npos));
  }
}

void checkDirectives() {
  const std::string sql =
      "select a from t1;\n"
      "-- quesail-fmt: off\n"
      "select   x,y   from   t2   where   x=1;\n"
      "-- quesail-fmt: on\n"
      "select b from t3;";
  const auto r = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, sql, {});
  assert(r.ok);
  assert(r.sql.find("SELECT a\nFROM t1;") != std::string::npos);
  assert(r.sql.find("select   x,y   from   t2   where   x=1;") != std::string::npos);
  assert(r.sql.find("SELECT b\nFROM t3;") != std::string::npos);

  const std::string blockSql =
      "select a from t1;\n"
      "/* quesail-fmt: off */\n"
      "select   z   from   t2;\n"
      "/* quesail-fmt: on */\n"
      "select b from t3;";
  const auto rb = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, blockSql, {});
  assert(rb.ok);
  assert(rb.sql.find("select   z   from   t2;") != std::string::npos);
  assert(rb.sql.find("SELECT b\nFROM t3;") != std::string::npos);
}

void checkSchemaConfigAndLayeredResolution() {
  // Schema 1:1 parity with dumpFormatStyle()
  std::set<std::string> dumpedKeys;
  std::istringstream in(dumpFormatStyle({}));
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line[0] == '#' || line.rfind("BasedOnStyle:", 0) == 0)
      continue;
    const auto colon = line.find(':');
    if (colon != std::string::npos)
      dumpedKeys.insert(line.substr(0, colon));
  }
  std::set<std::string> schemaKeys;
  int routineParamLabelHits = 0;
  for (const auto &d : formatStyleSchema()) {
    assert(schemaKeys.insert(d.key).second);
    if (d.label.find("函数 / 过程参数") != std::string::npos) {
      assert(d.key == "RoutineParameters");
      assert(d.category == FormatOptionCategory::Routines);
      ++routineParamLabelHits;
    }
  }
  assert(routineParamLabelHits == 1);
  assert(dumpedKeys == schemaKeys);

  // Tolerant unknown-key warnings
  const auto tol = parseFormatStyleConfig("IndentWidth: 4\nFutureKey: 123\nColumnLimit: 5\n", {}, false);
  assert(tol.style.indentWidth == 4);
  assert(tol.style.columnLimit == 40);
  assert(tol.warnings.size() == 2);

  // JSON round-trip
  FormatStyle src = formatPreset("DataGrip");
  const std::string json = dumpFormatStyleJson(src);
  const auto fromJson = parseFormatStyleConfig(json, {}, true);
  assert(dumpFormatStyle(fromJson.style) == dumpFormatStyle(src));

  // INI dialect section parsing
  const auto ini = parseFormatStyleConfig(
      "IndentWidth: 2\n[dialect.postgresql]\nIndentWidth: 4\nKeywordCase: Lower\n", {}, false);
  assert(ini.style.indentWidth == 2);
  assert(ini.dialectOverrides.count("postgresql") == 1);

  // Temp-directory .quesail-format discovery + 4-layer merge precedence
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / "quesail_fmt_layered_test";
  fs::remove_all(root);
  const fs::path sub = root / "queries" / "analytics";
  fs::create_directories(sub);
  {
    std::ofstream cfgFile(root / ".quesail-format");
    cfgFile << "IndentWidth: 3\nKeywordCase: Lower\n"
            << "[dialect.postgresql]\nIndentWidth: 6\n";
  }
  const fs::path script = sub / "report.sql";
  const auto found = findProjectFormatConfig(script.string());
  assert(found.has_value());
  assert(fs::equivalent(*found, root / ".quesail-format"));

  LayeredFormatConfig layered;
  layered.base = formatPreset("Readable");
  layered.dialectOverrideConfigs["postgresql"] = "TabWidth: 8\n";
  layered.discoverProjectFile = true;
  const FormatStyle pgEff = resolveFormatStyle(Dialect::PostgreSQL, layered, script.string());
  assert(pgEff.tabWidth == 8);       // layer 2 user dialect override
  assert(pgEff.keywordCase == KeywordCase::Lower); // layer 3 project global
  assert(pgEff.indentWidth == 6);    // layer 3 project dialect section

  const FormatStyle myEff = resolveFormatStyle(Dialect::MySQL, layered, script.string());
  assert(myEff.indentWidth == 3);
  assert(myEff.keywordCase == KeywordCase::Lower);

  fs::remove_all(root);
}

void checkBestEffortMalformedSql() {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"select   a,  b,  from   users   where   id = ;", "SELECT a, b,\nFROM users\nWHERE id =;"},
      {"select a,b from t left join s on; select x from y where a=1 and",
       "SELECT a, b\nFROM t\nLEFT JOIN s\nON;\n\nSELECT x\nFROM y\nWHERE a = 1\n  AND"},
      {"select a,b from t where (a=1 and b=2; select c,d from s;",
       "SELECT a, b\nFROM t\nWHERE (a = 1 AND b = 2;\n\nSELECT c, d\nFROM s;"},
      {"select a,b from t where a=1) and b=2;",
       "SELECT a, b\nFROM t\nWHERE a = 1)\n  AND b = 2;"},
      {"create table t (id int primary key, name varchar(50), );",
       "CREATE TABLE t (\n  id int PRIMARY KEY,\n  name varchar(50),\n);"},
      {"select   a,b   from   users   where   name = 'unterminated",
       "SELECT a, b\nFROM users\nWHERE name = 'unterminated"},
      {"select   a,b   from   users   /* unclosed comment",
       "SELECT a, b\nFROM users /* unclosed comment"},
      {"select a,b from ${schema}.orders where id=#{userId} and status=1;",
       "SELECT a, b\nFROM ${schema}.orders\nWHERE id = #{userId}\n  AND STATUS = 1;"},
  };
  FormatOptions bestOpts;
  bestOpts.bestEffortOnSyntaxError = true;
  for (const auto &[input, expected] : cases) {
    const auto r1 = cst::formatSqlPreferred(Dialect::PostgreSQL, input, {}, bestOpts);
    if (!r1.ok() || r1.sql != expected) {
      std::cerr << "Best-effort mismatch:\n  IN : " << input
                << "\n  GOT: " << r1.sql << "\n  EXP: " << expected << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::PostgreSQL, r1.sql, {}, bestOpts);
    if (!r2.ok() || r2.sql != r1.sql) {
      std::cerr << "Best-effort not idempotent:\n  R1: " << r1.sql
                << "\n  R2: " << r2.sql << "\n";
      assert(false);
    }
  }
  // Verify bestEffortOnSyntaxError flag & strict mode preservation
  {
    const std::string broken = "select from ((;";
    const auto strictRes = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, broken);
    assert(strictRes.ok && strictRes.verbatimErrorStatements >= 1 &&
           strictRes.bestEffortFormattedStatements == 0 &&
           strictRes.sql.find("select from ((;") != std::string::npos);

    const auto bestRes = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, broken, {}, bestOpts);
    assert(bestRes.ok && bestRes.bestEffortFormattedStatements >= 1 &&
           bestRes.sql.find("SELECT") != std::string::npos);

    assert(!formatSql(Dialect::MySQL, "SELECT 'unterminated;").ok());
  }
}

void checkPhase2SemanticLayoutAndEditorConfig() {
  // 1. AlignCaseWhen
  {
    FormatStyle st;
    st.alignCaseWhen = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "select case when a = 1 then 'x' when very_long_cond = 2 then 'y' else 'z' end from t;",
        st);
    assert(r.ok);
    const auto t1 = r.sql.find("THEN 'x'");
    const auto t2 = r.sql.find("THEN 'y'");
    assert(t1 != std::string::npos && t2 != std::string::npos);
    const auto c1 = t1 - (r.sql.rfind('\n', t1) == std::string::npos ? 0 : r.sql.rfind('\n', t1) + 1);
    const auto c2 = t2 - (r.sql.rfind('\n', t2) == std::string::npos ? 0 : r.sql.rfind('\n', t2) + 1);
    assert(c1 == c2);
    assert(cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
  }
  // 2. BreakWindowClauses
  {
    FormatStyle st;
    st.breakWindowClauses = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "select sum(amount) over (partition by dept order by ts desc rows between unbounded preceding and current row) from s;",
        st);
    assert(r.ok && r.sql.find("OVER (\n") != std::string::npos &&
           r.sql.find("\n    PARTITION BY") != std::string::npos &&
           r.sql.find("\n    ORDER BY") != std::string::npos &&
           r.sql.find("\n    ROWS BETWEEN") != std::string::npos);
    assert(cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
  }
  // 3. InListItemsPerLine (leaves IN (SELECT ...) untouched!)
  {
    FormatStyle st;
    st.inListItemsPerLine = 3;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "select id from t where id in (1, 2, 3, 4, 5, 6, 7);",
        st);
    assert(r.ok && r.sql.find("1, 2, 3,\n") != std::string::npos &&
           r.sql.find("4, 5, 6,\n") != std::string::npos);
    assert(cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
  }
  // 4. AlignDeclareVariables
  {
    FormatStyle st;
    st.alignDeclareVariables = true;
    const auto r = cst::formatSqlPreferred(
        Dialect::PostgreSQL,
        "declare x int := 1; very_long_var varchar(20) := 'hi'; begin select x; end;",
        st);
    assert(r.ok());
    const auto d1 = r.sql.find("INT") != std::string::npos ? r.sql.find("INT") : r.sql.find("int");
    const auto d2 = r.sql.find("VARCHAR(20)") != std::string::npos ? r.sql.find("VARCHAR(20)") : r.sql.find("varchar(20)");
    assert(d1 != std::string::npos && d2 != std::string::npos);
    const auto c1 = d1 - (r.sql.rfind('\n', d1) == std::string::npos ? 0 : r.sql.rfind('\n', d1) + 1);
    const auto c2 = d2 - (r.sql.rfind('\n', d2) == std::string::npos ? 0 : r.sql.rfind('\n', d2) + 1);
    assert(c1 == c2);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
  }
  // 5. BreakBooleanGroups
  {
    FormatStyle st;
    st.breakBooleanGroups = true;
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "select id from t where (a = 1 and b = 2) or (c = 3 and d = 4);",
        st);
    assert(r.ok && r.sql.find("(a = 1\n") != std::string::npos &&
           r.sql.find("(c = 3\n") != std::string::npos);
    assert(cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
  }
  // 6. .editorconfig fallback + .quesail-format precedence
  {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "quesail_fmt_editorconfig_test";
    fs::remove_all(root);
    fs::create_directories(root / "sub");
    {
      std::ofstream ecFile(root / ".editorconfig");
      ecFile << "root = true\n"
             << "[*.sql]\n"
             << "indent_style = tab\n"
             << "indent_size = 4\n"
             << "tab_width = 4\n"
             << "end_of_line = crlf\n"
             << "insert_final_newline = true\n"
             << "max_line_length = 120\n";
    }
    LayeredFormatConfig cfg;
    cfg.discoverProjectFile = true;
    const auto ecEff = resolveFormatStyle(Dialect::PostgreSQL, cfg, (root / "sub" / "a.sql").string());
    assert(ecEff.useTabs && ecEff.indentWidth == 4 && ecEff.tabWidth == 4 &&
           ecEff.lineEnding == LineEnding::CRLF && ecEff.finalNewline && ecEff.columnLimit == 120);
    // Add .quesail-format overriding indentWidth & useTabs while inheriting .editorconfig finalNewline
    {
      std::ofstream qf(root / "sub" / ".quesail-format");
      qf << "UseTabs: false\nIndentWidth: 2\n";
    }
    const auto qfEff = resolveFormatStyle(Dialect::PostgreSQL, cfg, (root / "sub" / "a.sql").string());
    assert(!qfEff.useTabs && qfEff.indentWidth == 2 && qfEff.finalNewline);
    fs::remove_all(root);
  }
  // 7. Dirty-range incremental statement formatting
  {
    const std::string doc =
        "select   a,b   from   t1;\n"
        "select   c,d   from   t2   where   c=1;\n"
        "select   e,f   from   t3;";
    const std::size_t midStart = doc.find("select   c,d");
    const auto res = cst::formatDirtyRangesPreservingTrivia(
        Dialect::PostgreSQL, doc, {{midStart, midStart + 10}});
    assert(res.ok);
    assert(res.newText.find("select   a,b   from   t1;") == 0);
    assert(res.newText.find("SELECT c, d\nFROM t2\nWHERE c = 1;") != std::string::npos);
    assert(res.newText.find("select   e,f   from   t3;") != std::string::npos);
  }
  // 8. Code string export helpers
  {
    const std::string q = "SELECT a, \"b\"\nFROM t;";
    const std::string qc = formatSqlAsCodeString(q, CodeStringStyle::QuotedConcat);
    assert(qc == "\"SELECT a, \\\"b\\\"\\n\" +\n\"FROM t;\"");
    const std::string tq = formatSqlAsCodeString(q, CodeStringStyle::TripleQuoteBlock);
    assert(tq.rfind("\"\"\"\n", 0) == 0 && tq.substr(tq.size() - 4) == "\n\"\"\"");
    const std::string bt = formatSqlAsCodeString("SELECT `${x}`", CodeStringStyle::BacktickTemplate);
    assert(bt == "`SELECT \\`\\${x}\\``");
  }
}

void checkDamengPlSqlFormatting() {
  const std::string dmFunc =
      "CREATE OR REPLACE FUNCTION COMPLEX_AUDIT_FUNC(p_dept_id IN VARCHAR2, p_mode IN VARCHAR2 DEFAULT 'STAT') RETURN VARCHAR2 AS\n"
      "-- 1. 变量声明\n"
      "v_summary VARCHAR2(4000) := '';\n"
      "v_emp_count NUMBER := 0;\n"
      "v_emp_name employees.employee_name%TYPE;\n"
      "v_emp_row employees%ROWTYPE;\n"
      "e_invalid_mode EXCEPTION;\n"
      "-- 2. 显式游标\n"
      "CURSOR c_emp(p_dept VARCHAR2) IS\n"
      "SELECT employee_id, employee_name, salary FROM employees WHERE dept_id = p_dept ORDER BY employee_id;\n"
      "BEGIN\n"
      "IF p_mode NOT IN ('STAT', 'RAISE') THEN\n"
      "RAISE e_invalid_mode;\n"
      "END IF;\n"
      "OPEN c_emp(p_dept_id);\n"
      "LOOP\n"
      "FETCH c_emp INTO v_emp_row;\n"
      "EXIT WHEN c_emp%NOTFOUND;\n"
      "IF p_mode = 'RAISE' AND v_emp_sal < 3000 THEN\n"
      "-- 低薪触发异常\n"
      "RAISE_APPLICATION_ERROR(-20001, '低薪: ' || v_emp_sal);\n"
      "END IF;\n"
      "IF c_emp%ROWCOUNT > 100 THEN\n"
      "EXIT;\n"
      "END IF;\n"
      "END LOOP;\n"
      "CLOSE c_emp;\n"
      "EXECUTE IMMEDIATE v_dynamic_sql INTO v_dynamic_cnt USING p_dept_id, v_avg_sal;\n"
      "IF SQL%ROWCOUNT > 0 THEN\n"
      "v_summary := 'ok';\n"
      "END IF;\n"
      "RETURN v_summary;\n"
      "EXCEPTION\n"
      "WHEN NO_DATA_FOUND THEN\n"
      "RETURN 'ERR:NO_DATA_FOUND';\n"
      "WHEN OTHERS THEN\n"
      "RETURN 'ERR:' || SQLCODE;\n"
      "END;\n"
      "/";

  FormatStyle nav = formatPreset("Navicat");
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;

  const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, dmFunc, nav, dmOpts);
  assert(r1.ok());
  assert(r1.sql.find("CREATE OR REPLACE FUNCTION") != std::string::npos);
  assert(r1.sql.find("employees.employee_name%TYPE;") != std::string::npos);
  assert(r1.sql.find("employees%ROWTYPE;") != std::string::npos);
  assert(r1.sql.find("c_emp%NOTFOUND;") != std::string::npos);
  assert(r1.sql.find("c_emp%ROWCOUNT") != std::string::npos);
  assert(r1.sql.find("SQL%ROWCOUNT") != std::string::npos);
  assert(r1.sql.find("-20001") != std::string::npos);
  assert(r1.sql.find("\n    CURSOR c_emp(p_dept VARCHAR2) IS\n") != std::string::npos);
  assert(r1.sql.find("\nIS\n") == std::string::npos);
  assert(r1.sql.find("AS -- 1. 变量声明") == std::string::npos);
  assert(r1.sql.find("\n    -- 1. 变量声明\n") != std::string::npos);
  assert(r1.sql.find("v_summary VARCHAR2(4000) := '';\n    v_emp_count") != std::string::npos);
  const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, nav, dmOpts);
  if (!r2.ok() || r2.sql != r1.sql) {
    std::cerr << "Dameng PL/SQL not idempotent:\n--- R1 ---\n" << r1.sql << "\n--- R2 ---\n" << r2.sql << "\n";
    assert(false);
  }

  // Tier 3 recovery on genuinely broken Dameng PL/SQL (unclosed paren + missing END IF)
  const std::string brokenDm =
      "CREATE OR REPLACE FUNCTION BROKEN_F(p_id IN NUMBER) RETURN NUMBER AS\n"
      "-- 声明\n"
      "v_x employees.employee_name%TYPE;\n"
      "BEGIN\n"
      "IF c_emp%NOTFOUND THEN\n"
      "RAISE_APPLICATION_ERROR(-20001, 'bad'\n"
      "END;\n/";
  const auto rb = cst::formatSqlPreferred(Dialect::Oracle, brokenDm, nav, dmOpts);
  assert(rb.ok());
  assert(rb.sql.find("CREATE OR REPLACE FUNCTION") != std::string::npos);
  assert(rb.sql.find("employees.employee_name%TYPE;") != std::string::npos);
  assert(rb.sql.find("c_emp%NOTFOUND") != std::string::npos);
  assert(rb.sql.find("-20001") != std::string::npos);
  assert(rb.sql.find("AS -- 声明") == std::string::npos);
  assert(rb.sql.find("\n    -- 声明\n") != std::string::npos);
  const auto rb2 = cst::formatSqlPreferred(Dialect::Oracle, rb.sql, nav, dmOpts);
  assert(rb2.ok() && rb2.sql == rb.sql);
}

void checkRoutineMaxEmptyLines() {
  // 1. Schema descriptor & config round-trip
  bool found = false;
  for (const auto &d : formatStyleSchema()) {
    if (d.key == "RoutineMaxEmptyLines") {
      assert(d.category == FormatOptionCategory::Routines);
      assert(d.type == FormatOptionType::UInt);
      assert(d.minVal == 0 && d.maxVal == 3);
      found = true;
    }
  }
  assert(found);
  assert(FormatStyle{}.routineMaxEmptyLines == 0);
  const auto parsed = parseFormatStyleConfig("RoutineMaxEmptyLines: 1", {}, true);
  assert(parsed.style.routineMaxEmptyLines == 1);
  assert(dumpFormatStyle(parsed.style).find("RoutineMaxEmptyLines: 1") != std::string::npos);
  const auto fromJson = parseFormatStyleConfig(dumpFormatStyleJson(parsed.style), {}, true);
  assert(fromJson.style.routineMaxEmptyLines == 1);

  auto countBlankLines = [](const std::string &text) {
    unsigned count = 0;
    std::size_t pos = 0;
    while ((pos = text.find("\n\n", pos)) != std::string::npos) {
      ++count;
      ++pos;
    }
    return count;
  };

  // 2. Dameng function with excessive blank lines + top-level statements after '/'
  const std::string dmSql =
      "CREATE OR REPLACE FUNCTION F_BLANK(p_id IN NUMBER) RETURN NUMBER AS\n"
      "v_emp_name employees.employee_name%TYPE;\n\n\n"
      "v_emp_sal employees.salary%TYPE;\n\n"
      "v_emp_row employees%ROWTYPE;\n\n"
      "BEGIN\n"
      "FETCH c_emp INTO v_emp_row;\n\n"
      "EXIT WHEN c_emp%NOTFOUND;\n\n"
      "IF v_emp_sal < 0 THEN\n"
      "RETURN -1;\n\n"
      "END IF;\n\n"
      "EXCEPTION\n"
      "WHEN NO_DATA_FOUND THEN\n\n"
      "RETURN 0;\n"
      "END;\n/\n\n"
      "SELECT 1 FROM dual;\n\n"
      "SELECT 2 FROM dual;";
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;

  FormatStyle defStyle;
  assert(defStyle.routineMaxEmptyLines == 0);
  const auto dm0 = cst::formatSqlPreferred(Dialect::Oracle, dmSql, defStyle, dmOpts);
  assert(dm0.ok());
  const auto endSlash = dm0.sql.find("\n/");
  assert(endSlash != std::string::npos);
  const std::string dmBody0 = dm0.sql.substr(0, endSlash);
  assert(dmBody0.find("\n\n") == std::string::npos);
  // Top-level statements keep blankLinesBetweenStatements == 1
  assert(dm0.sql.find("SELECT 1\nFROM dual;\n\nSELECT 2\nFROM dual;") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, dm0.sql, defStyle, dmOpts).sql == dm0.sql);

  FormatStyle oneStyle = parsed.style;
  const auto dm1 = cst::formatSqlPreferred(Dialect::Oracle, dmSql, oneStyle, dmOpts);
  assert(dm1.ok());
  const auto endSlash1 = dm1.sql.find("\n/");
  assert(endSlash1 != std::string::npos);
  const std::string dmBody1 = dm1.sql.substr(0, endSlash1);
  assert(dmBody1.find("employees.employee_name%TYPE;\n\nv_emp_sal") != std::string::npos ||
         dmBody1.find("employees.employee_name%TYPE;\n\n  v_emp_sal") != std::string::npos);
  assert(dmBody1.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, dm1.sql, oneStyle, dmOpts).sql == dm1.sql);

  // 3. MySQL procedure & trigger
  const std::string myProc =
      "CREATE PROCEDURE p_blank()\nBEGIN\nSELECT 1;\n\n\nSELECT 2;\n\nSELECT 3;\nEND;";
  const auto mp0 = cst::formatSqlPreferred(Dialect::MySQL, myProc, defStyle);
  assert(mp0.ok() && mp0.sql.find("\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, mp0.sql, defStyle).sql == mp0.sql);

  const auto mp1 = cst::formatSqlPreferred(Dialect::MySQL, myProc, oneStyle);
  assert(mp1.ok() && mp1.sql.find("\n\n") != std::string::npos &&
         mp1.sql.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, mp1.sql, oneStyle).sql == mp1.sql);

  const std::string myTrig =
      "CREATE TRIGGER t_blank AFTER INSERT ON items FOR EACH ROW\n"
      "BEGIN\nINSERT INTO log_a VALUES (1);\n\n\nINSERT INTO log_b VALUES (2);\nEND;";
  const auto mt0 = cst::formatSqlPreferred(Dialect::MySQL, myTrig, defStyle);
  assert(mt0.ok() && mt0.sql.find("\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, mt0.sql, defStyle).sql == mt0.sql);

  const auto mt1 = cst::formatSqlPreferred(Dialect::MySQL, myTrig, oneStyle);
  assert(mt1.ok() && mt1.sql.find("\n\n") != std::string::npos &&
         mt1.sql.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, mt1.sql, oneStyle).sql == mt1.sql);

  // 4. PostgreSQL $$ SQL and PL/pgSQL routine bodies
  const std::string pgSqlFunc =
      "CREATE FUNCTION f_sql_blank() RETURNS int LANGUAGE sql AS $$\n"
      "SELECT 1;\n\n\nSELECT 2;\n$$;";
  const auto ps0 = cst::formatSqlPreferred(Dialect::PostgreSQL, pgSqlFunc, defStyle);
  assert(ps0.ok() && countBlankLines(ps0.sql) == 0);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, ps0.sql, defStyle).sql == ps0.sql);

  const auto ps1 = cst::formatSqlPreferred(Dialect::PostgreSQL, pgSqlFunc, oneStyle);
  assert(ps1.ok() && countBlankLines(ps1.sql) == 1 &&
         ps1.sql.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, ps1.sql, oneStyle).sql == ps1.sql);

  const std::string pgPlFunc =
      "CREATE FUNCTION f_pl_blank() RETURNS int LANGUAGE plpgsql AS $$\n"
      "BEGIN\nPERFORM 1;\n\n\nPERFORM 2;\n\nRETURN 1;\nEND;\n$$;";
  const auto pp0 = cst::formatSqlPreferred(Dialect::PostgreSQL, pgPlFunc, defStyle);
  assert(pp0.ok() && countBlankLines(pp0.sql) == 0);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, pp0.sql, defStyle).sql == pp0.sql);

  const auto pp1 = cst::formatSqlPreferred(Dialect::PostgreSQL, pgPlFunc, oneStyle);
  assert(pp1.ok() && countBlankLines(pp1.sql) >= 1 &&
         pp1.sql.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, pp1.sql, oneStyle).sql == pp1.sql);
}

void checkShortFunctionCallsAndComplexCteWindowFormatting() {
  // 1. Short function calls stay inline on long Dameng PL/SQL lines (Tier 2)
  const std::string dmShortFn =
      "CREATE OR REPLACE FUNCTION F_AUDIT(p_dept_id IN VARCHAR2, p_mode IN VARCHAR2) RETURN VARCHAR2 AS\n"
      "v_dept_name VARCHAR2(100);\n"
      "v_emp_count NUMBER := 0;\n"
      "v_avg_sal NUMBER := 0;\n"
      "v_below_cnt NUMBER := 0;\n"
      "v_above_cnt NUMBER := 0;\n"
      "v_hist_avg NUMBER;\n"
      "v_report CLOB := '';\n"
      "e_bad_threshold EXCEPTION;\n"
      "BEGIN\n"
      "IF p_mode IS NULL THEN\n"
      "RAISE e_bad_threshold;\n"
      "END IF;\n"
      "v_report := 'DEPT=' || v_dept_name || '|MODE=' || p_mode || '|CNT=' || v_emp_count || '|AVG=' || ROUND(v_avg_sal, 2) || '|BELOW=' || v_below_cnt || '|ABOVE=' || v_above_cnt || '|HIST=' || NVL(TO_CHAR(v_hist_avg), 'NULL') || '|' || v_report;\n"
      "RETURN v_report;\n"
      "END;\n/";
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;
  for (const auto *preset : {"Readable", "Navicat", "DataGrip"}) {
    const FormatStyle st = formatPreset(preset);
    const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, dmShortFn, st, dmOpts);
    assert(r1.ok());
    assert(r1.sql.find("ROUND(v_avg_sal, 2)") != std::string::npos);
    assert(r1.sql.find("NVL(TO_CHAR(v_hist_avg), 'NULL')") != std::string::npos);
    assert(r1.sql.find("ROUND(\n") == std::string::npos);
    const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, st, dmOpts);
    assert(r2.ok() && r2.sql == r1.sql);
  }

  // 2. Oracle/Dameng named RAISE <exception_name>; compiles cleanly
  const std::string raiseFn =
      "CREATE OR REPLACE FUNCTION F_RAISE(p_x IN NUMBER) RETURN NUMBER AS\n"
      "e_bad_threshold EXCEPTION;\n"
      "BEGIN\n"
      "IF p_x < 0 THEN\n"
      "RAISE e_bad_threshold;\n"
      "END IF;\n"
      "RETURN p_x;\n"
      "END;";
  const auto rc = compileRoutine(Dialect::Oracle, raiseFn, dmOpts.language);
  if (!rc.ok()) {
    std::cerr << "Named RAISE failed to compile:\n";
    for (const auto &d : rc.diagnostics) std::cerr << "  " << d.message << "\n";
    assert(false);
  }

  // 3. Complex CTE + CONNECT BY + OVER window functions (Tier 1)
  const std::string cteSql =
      "WITH dept_tree AS (SELECT department_id, department_name, parent_id, LEVEL AS lvl, "
      "SYS_CONNECT_BY_PATH(department_name, '/') AS path, CONNECT_BY_ROOT department_name AS root_name, "
      "CONNECT_BY_ISLEAF AS is_leaf FROM departments START WITH parent_id IS NULL "
      "CONNECT BY PRIOR department_id = parent_id), "
      "emp_stats AS (SELECT e.employee_id, e.employee_name, e.department_id, e.salary, "
      "ROW_NUMBER() OVER (PARTITION BY e.department_id ORDER BY e.salary DESC) AS rn, "
      "RANK() OVER (PARTITION BY e.department_id ORDER BY e.salary DESC) AS rk, "
      "ROUND(e.salary / NULLIF(SUM(e.salary) OVER (PARTITION BY e.department_id), 0) * 100, 2) AS pct_of_dept "
      "FROM employees e) "
      "SELECT * FROM emp_stats JOIN dept_tree ON emp_stats.department_id = dept_tree.department_id;";
  for (const auto *preset : {"Readable", "Navicat", "DataGrip"}) {
    const FormatStyle st = formatPreset(preset);
    const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, cteSql, st, dmOpts);
    assert(r1.ok());
    if ((r1.sql.find("SYS_CONNECT_BY_PATH(department_name, '/')") == std::string::npos &&
         r1.sql.find("sys_connect_by_path(department_name, '/')") == std::string::npos) ||
        r1.sql.find("ORDER BY e.salary DESC)") == std::string::npos ||
        r1.sql.find("\n  START WITH ") == std::string::npos && r1.sql.find("\n    START WITH ") == std::string::npos ||
        r1.sql.find("\n  CONNECT BY ") == std::string::npos && r1.sql.find("\n    CONNECT BY ") == std::string::npos ||
        r1.sql.find("),\nemp_stats AS (") == std::string::npos) {
      std::cerr << "CTE format issue for preset " << preset << ":\n" << r1.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, st, dmOpts);
    if (!r2.ok() || r2.sql != r1.sql) {
      std::cerr << "CTE not idempotent for preset " << preset << ":\n--- R1 ---\n"
                << r1.sql << "\n--- R2 ---\n" << r2.sql << "\n";
      assert(false);
    }
  }
}

void checkCaseInAggregateAndSelectListAlignment() {
  const std::string q1 =
      "SELECT COUNT(CASE WHEN er.salary < 3000 THEN 1 END) AS low_cnt, "
      "COUNT(CASE WHEN er.salary BETWEEN 3000 AND 9999 THEN 1 END) AS mid_cnt, "
      "COUNT(CASE WHEN er.salary >= 10000 THEN 1 END) AS high_cnt, "
      "CASE WHEN AVG(er.salary) > 8000 THEN 'HIGH' "
      "WHEN AVG(er.salary) > 5000 THEN 'MID' "
      "ELSE 'LOW' END AS dept_level "
      "FROM emp_ranked er;";
  const std::string q2 =
      "SELECT MAX(CASE WHEN er.rn = 1 THEN er.employee_name END) AS top1_emp, "
      "MAX(CASE WHEN er.rn = 1 THEN er.salary END) AS top1_sal, "
      "MAX(CASE WHEN er.rn = 2 THEN er.employee_name END) AS top2_emp, "
      "MAX(CASE WHEN er.rn = 2 THEN er.salary END) AS top2_sal "
      "FROM dept_tree dt;";
  for (const auto *preset : {"Readable", "Navicat", "DataGrip"}) {
    const FormatStyle st = formatPreset(preset);
    const std::string ind(st.continuationIndentWidth, ' ');
    const std::string countCaseInd(st.continuationIndentWidth + 6, ' ');
    const std::string countWhenInd(st.continuationIndentWidth + 6 + st.indentWidth, ' ');
    const std::string maxCaseInd(st.continuationIndentWidth + 4, ' ');
    const std::string maxWhenInd(st.continuationIndentWidth + 4 + st.indentWidth, ' ');
    const std::string whenInd(st.continuationIndentWidth + st.indentWidth, ' ');

    const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, q1, st);
    assert(r1.ok());
    const auto colOf = [&](const std::string &s, std::size_t pos) {
      const auto nl = s.rfind('\n', pos);
      return nl == std::string::npos ? pos : pos - nl - 1;
    };
    const bool firstOnSelectLine = st.selectList == ListLayout::Fit &&
        (r1.sql.find("SELECT COUNT(CASE\n") == 0 || r1.sql.find("SELECT count(CASE\n") == 0);
    if (r1.sql.find("END) AS low_cnt, COUNT(CASE") != std::string::npos ||
        r1.sql.find("END) AS low_cnt, count(CASE") != std::string::npos ||
        r1.sql.find("END) AS high_cnt, CASE") != std::string::npos ||
        (!firstOnSelectLine &&
         r1.sql.find("\n" + ind + "COUNT(CASE\n") == std::string::npos &&
         r1.sql.find("\n" + ind + "count(CASE\n") == std::string::npos) ||
        r1.sql.find("\n" + ind + "CASE\n") == std::string::npos ||
        r1.sql.find("\n" + countWhenInd + "WHEN er.salary BETWEEN") == std::string::npos ||
        r1.sql.find("\n" + countCaseInd + "END) AS mid_cnt,") == std::string::npos ||
        r1.sql.find("\n" + whenInd + "WHEN AVG(er.salary) > 5000") == std::string::npos &&
            r1.sql.find("\n" + whenInd + "WHEN avg(er.salary) > 5000") == std::string::npos ||
        r1.sql.find("\n" + ind + "END AS dept_level") == std::string::npos) {
      std::cerr << "CASE aggregate alignment issue for " << preset << " (q1):\n" << r1.sql << "\n";
      assert(false);
    }
    if (firstOnSelectLine) {
      const std::size_t c0 = r1.sql.find("CASE");
      const std::size_t w0 = r1.sql.find("WHEN er.salary < 3000");
      const std::size_t e0 = r1.sql.find("END) AS low_cnt");
      assert(colOf(r1.sql, w0) == colOf(r1.sql, c0) + st.indentWidth);
      assert(colOf(r1.sql, e0) == colOf(r1.sql, c0));
    }
    const auto r1b = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, st);
    assert(r1b.ok() && r1b.sql == r1.sql);

    const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, q2, st);
    assert(r2.ok());
    const bool q2FirstOnSelect = st.selectList == ListLayout::Fit &&
        (r2.sql.find("SELECT MAX(CASE\n") == 0 || r2.sql.find("SELECT max(CASE\n") == 0);
    if (r2.sql.find("END) AS top1_emp, MAX(CASE") != std::string::npos ||
        r2.sql.find("END) AS top1_emp, max(CASE") != std::string::npos ||
        r2.sql.find("END) AS top1_sal, MAX(CASE") != std::string::npos ||
        r2.sql.find("END) AS top1_sal, max(CASE") != std::string::npos ||
        (!q2FirstOnSelect &&
         r2.sql.find("\n" + ind + "MAX(CASE\n") == std::string::npos &&
         r2.sql.find("\n" + ind + "max(CASE\n") == std::string::npos) ||
        r2.sql.find("\n" + maxWhenInd + "WHEN er.rn = 2 THEN er.salary") == std::string::npos ||
        r2.sql.find("\n" + maxCaseInd + "END) AS top2_sal\n") == std::string::npos) {
      std::cerr << "CASE aggregate alignment issue for " << preset << " (q2):\n" << r2.sql << "\n";
      assert(false);
    }
    const auto r2b = cst::formatSqlPreferred(Dialect::Oracle, r2.sql, st);
    assert(r2b.ok() && r2b.sql == r2.sql);
  }
}

void checkDamengAssociativeArrayAndBulkCollect() {
  const std::string dmCol =
      "CREATE OR REPLACE FUNCTION F_GRADE_CNT RETURN VARCHAR2 AS\n"
      "  TYPE t_grade_cnt IS TABLE OF NUMBER INDEX BY VARCHAR2(10);\n"
      "  TYPE t_id_list IS TABLE OF NUMBER;\n"
      "  v_cnt t_grade_cnt;\n"
      "  v_ids t_id_list;\n"
      "  v_key VARCHAR2(10);\n"
      "  v_err VARCHAR2(200);\n"
      "BEGIN\n"
      "  v_cnt('A') := 1;\n"
      "  v_cnt('B') := v_cnt('A') + 2;\n"
      "  IF v_cnt.EXISTS('A') THEN\n"
      "    v_key := v_cnt.FIRST;\n"
      "  END IF;\n"
      "  SELECT 1 BULK COLLECT INTO v_ids FROM dual;\n"
      "  RETURN v_key || ':' || v_cnt.COUNT;\n"
      "EXCEPTION\n"
      "  WHEN OTHERS THEN\n"
      "    v_err := SQLCODE || ':' || SQLERRM;\n"
      "    RETURN v_err;\n"
      "END;";
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;

  const auto rc = compileRoutine(Dialect::Oracle, dmCol, dmOpts.language);
  if (!rc.ok()) {
    std::cerr << "Dameng associative array failed to compile:\n";
    for (const auto &d : rc.diagnostics) std::cerr << "  " << d.message << "\n";
    assert(false);
  }
  assert(rc.model.oracleCollectionTypes.size() == 3);

  const FormatStyle st = formatPreset("Navicat");
  const auto f1 = cst::formatSqlPreferred(Dialect::Oracle, dmCol, st, dmOpts);
  assert(f1.ok());
  assert(f1.sql.find("TYPE t_grade_cnt IS TABLE OF NUMBER INDEX BY VARCHAR2(10);") != std::string::npos);
  const auto f2 = cst::formatSqlPreferred(Dialect::Oracle, f1.sql, st, dmOpts);
  assert(f2.ok() && f2.sql == f1.sql);

  // Also allow Dameng INT/INTEGER in INDEX BY
  const std::string dmIntIdx =
      "CREATE OR REPLACE FUNCTION F_INT_IDX RETURN NUMBER AS\n"
      "  TYPE t_arr IS TABLE OF VARCHAR2(20) INDEX BY INT;\n"
      "  v_arr t_arr;\n"
      "BEGIN\n"
      "  v_arr(1) := 'ok';\n"
      "  RETURN v_arr.COUNT;\n"
      "END;";
  const auto rcInt = compileRoutine(Dialect::Oracle, dmIntIdx, dmOpts.language);
  if (!rcInt.ok()) {
    std::cerr << "Dameng INDEX BY INT failed to compile:\n";
    for (const auto &d : rcInt.diagnostics) std::cerr << "  " << d.message << "\n";
    assert(false);
  }
}

void checkInsertValuesAndDamengCompatCases() {
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;
  const FormatStyle nav = formatPreset("Navicat");

  // Case #9: CONNECT BY PRIOR / CONNECT_BY_ROOT / CONNECT_BY_ISLEAF uppercased
  const std::string c9 =
      "SELECT department_id, department_name, parent_id, level, "
      "sys_connect_by_path(department_name, '/') path, "
      "connect_by_root department_name root_name, "
      "connect_by_isleaf is_leaf "
      "FROM departments START WITH parent_id IS NULL "
      "connect BY prior department_id = parent_id;";
  const auto r9 = cst::formatSqlPreferred(Dialect::Oracle, c9, nav, dmOpts);
  assert(r9.ok());
  assert(r9.sql.find("CONNECT BY PRIOR") != std::string::npos);
  assert(r9.sql.find("CONNECT_BY_ROOT") != std::string::npos);
  assert(r9.sql.find("CONNECT_BY_ISLEAF") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, r9.sql, nav, dmOpts).sql == r9.sql);

  // Case #12: multi-row INSERT VALUES keeps table name casing, breaks per row, keeps row inline
  const std::string c12 =
      "INSERT INTO employees(employee_id, employee_name, salary, dept_id, status) "
      "VALUES ('E101', '测试甲', 5000, 'D01', 'ACTIVE'), "
      "('E102', '测试乙', 6000, 'D01', 'ACTIVE'), "
      "('E103', '测试丙', 7000, 'D02', 'ACTIVE');";
  const auto r12 = cst::formatSqlPreferred(Dialect::Oracle, c12, nav, dmOpts);
  if (!r12.ok() || r12.sql.find("INSERT INTO employees(") == std::string::npos ||
      r12.sql.find("VALUES\n    ('E101', '测试甲', 5000, 'D01', 'ACTIVE'),\n"
                   "    ('E102', '测试乙', 6000, 'D01', 'ACTIVE'),\n"
                   "    ('E103', '测试丙', 7000, 'D02', 'ACTIVE');") == std::string::npos) {
    std::cerr << "Case #12 unexpected:\n" << r12.sql << "\n";
    assert(false);
  }
  assert(cst::formatSqlPreferred(Dialect::Oracle, r12.sql, nav, dmOpts).sql == r12.sql);

  // Case #18: trigger body first function call stays inline
  const std::string c18 =
      "create or replace trigger trg_bad before insert on employees for each row "
      "begin if:new.salary<0 then raise_application_error(-20001,'salary negative');end if;end;\n/";
  const auto r18 = cst::formatSqlPreferred(Dialect::Oracle, c18, nav, dmOpts);
  assert(r18.ok());
  assert(r18.sql.find("raise_application_error(-20001, 'salary negative');") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, r18.sql, nav, dmOpts).sql == r18.sql);

  // Case #25: Dameng compat backtick / double-quote / bracket identifier mix
  const std::string c25 = "select `employee_id`,\"employee_name\",[salary] from employees where dept_id='D01';";
  const auto r25 = cst::formatSqlPreferred(Dialect::Oracle, c25, nav, dmOpts);
  assert(r25.ok());
  assert(r25.sql.find("`employee_id`") != std::string::npos);
  assert(r25.sql.find("\"employee_name\"") != std::string::npos);
  assert(r25.sql.find("\n    [salary]") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, r25.sql, nav, dmOpts).sql == r25.sql);

  // Case #27: numeric literals with _ separators and scientific notation stay intact & idempotent
  const std::string c27 = "select 1_000_000 as big_num,1.5e3 as sci_num,0.0001 as tiny from dual;";
  const auto r27 = cst::formatSqlPreferred(Dialect::Oracle, c27, nav, dmOpts);
  if (!r27.ok() || r27.sql.find("1_000_000") == std::string::npos ||
      r27.sql.find("1.5e3") == std::string::npos) {
    std::cerr << "Case #27 unexpected:\n" << r27.sql << "\n";
    assert(false);
  }
  assert(cst::formatSqlPreferred(Dialect::Oracle, r27.sql, nav, dmOpts).sql == r27.sql);

  // Case #28: nested CASE after subquery stays indented & idempotent
  const std::string c28 =
      "select employee_id,case when dept_id in(select department_id from departments where parent_id='D00')"
      "then case when salary>(select avg(salary)from employees)then 'HIGH'else'LOW'end else'OTHER'end as flag from employees;";
  const auto r28 = cst::formatSqlPreferred(Dialect::Oracle, c28, nav, dmOpts);
  assert(r28.ok());
  assert(r28.sql.find("\nEND\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, r28.sql, nav, dmOpts).sql == r28.sql);

  // Case #29: MERGE ... INSERT(...) VALUES (...) stays idempotent
  const std::string c29 =
      "merge into dept_audit_tree t using(select department_id,department_name from departments)s "
      "on(t.dept_id=s.department_id)when matched then update set t.dept_name=s.department_name,t.sync_time=sysdate "
      "when not matched then insert(t.dept_id,t.dept_name,t.sync_time)values(s.department_id,s.department_name,sysdate);";
  const auto r29 = cst::formatSqlPreferred(Dialect::Oracle, c29, nav, dmOpts);
  assert(r29.ok());
  assert(cst::formatSqlPreferred(Dialect::Oracle, r29.sql, nav, dmOpts).sql == r29.sql);
}

void checkUnclosedQuoteIsolationAndLiterals() {
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;
  const FormatStyle nav = formatPreset("Navicat");

  // Case #35: hex, prefixed string, and binary literals stay glued and idempotent
  const std::string c35 = "select 0x1F, X'1F', 0b1010 from dual;";
  const auto r35 = cst::formatSqlPreferred(Dialect::Oracle, c35, nav, dmOpts);
  if (!r35.ok() || r35.sql.find("0x1F") == std::string::npos ||
      r35.sql.find("X'1F'") == std::string::npos ||
      r35.sql.find("0b1010") == std::string::npos ||
      r35.sql.find("0 x1F") != std::string::npos ||
      r35.sql.find("X '1F'") != std::string::npos ||
      r35.sql.find("0 b1010") != std::string::npos) {
    std::cerr << "Case #35 unexpected:\n" << r35.sql << "\n";
    assert(false);
  }
  assert(cst::formatSqlPreferred(Dialect::Oracle, r35.sql, nav, dmOpts).sql == r35.sql);

  // Multi-statement script containing valid multiline string (#34), nested block comment (#40),
  // scientific notation (#36), trailing line comments (#41), unbalanced parens (#45/#46),
  // and an unclosed single quote (#47) followed by #48, #49, #50, #80.
  const std::string script =
      "-- 31. 全角括号混入\n"
      "select employee_id from employees where (dept_id＝'D01'）and salary>3000;\n\n"
      "-- 34. 多行字符串字面量跨行\n"
      "select '第一行\n第二行\n第三行' as multi_line from dual;\n\n"
      "-- 35. 十六进制字面量\n"
      "select 0x1F, X'1F', 0b1010 from dual;\n\n"
      "-- 36. 科学计数法带正负号\n"
      "select 1.5e+3, 2.5E-4, +1.0e0, -1.0e0 from dual;\n\n"
      "-- 40. 嵌套注释\n"
      "select /* 外层 /* 内层 */ 外层继续 */ employee_id from employees;\n\n"
      "-- 41. 行注释\n"
      "select employee_id from employees -- 注释\n"
      "where dept_id='D01' -- 另一注释\n"
      "and salary>3000;\n\n"
      "-- 45. 缺右括号\n"
      "select employee_id from employees where (dept_id='D01' and salary>3000;\n\n"
      "-- 46. 多右括号\n"
      "select employee_id from employees where dept_id='D01' and salary>3000);\n\n"
      "-- 47. 引号不匹配（缺少右引号）\n"
      "select 'unclosed string from dual;\n\n"
      "-- 48. 标识符含特殊字符\n"
      "select \"员工 编号\" from \"员工 表\" where \"部门 ID\"='D01';\n\n"
      "-- 49. 标识符含中划线\n"
      "select \"emp-id\" from \"emp-table\" where \"dept-id\"='D01';\n\n"
      "-- 50. 关键字作标识符\n"
      "select select, from, where from employees;\n\n"
      "-- 80. INTERSECT 与 EXCEPT 混用\n"
      "select dept_id from employees intersect select department_id from departments except select 'D99' from dual;\n";

  const auto rFull = cst::formatSqlPreferred(Dialect::Oracle, script, nav, dmOpts);
  if (!rFull.ok()) {
    std::cerr << "Full script format failed\n";
    assert(false);
  }
  // #34 multiline string preserved intact
  assert(rFull.sql.find("'第一行\n第二行\n第三行'") != std::string::npos);
  // #35 hex/binary literals intact
  assert(rFull.sql.find("0x1F") != std::string::npos);
  assert(rFull.sql.find("X'1F'") != std::string::npos);
  assert(rFull.sql.find("0b1010") != std::string::npos);
  // #36 signed scientific notation preserved cleanly
  assert(rFull.sql.find("+1.0e0") != std::string::npos);
  assert(rFull.sql.find("-1.0e0") != std::string::npos);
  // #40 nested block comment keeps */ intact
  assert(rFull.sql.find("* /") == std::string::npos);
  assert(rFull.sql.find("/* 外层 /* 内层 */ 外层继续 */") != std::string::npos);
  // #41 AND indented after line comment
  assert(rFull.sql.find("\n    AND salary > 3000;") != std::string::npos);
  // #47 comment stays attached without blank line
  assert(rFull.sql.find("-- 47. 引号不匹配（缺少右引号）\nselect 'unclosed string from dual;") != std::string::npos);
  // #48 and #80 are formatted properly and NEVER quote-inverted
  if (rFull.sql.find("' D01 '") != std::string::npos ||
      rFull.sql.find("' D99 '") != std::string::npos ||
      rFull.sql.find("SELECT \"员工 编号\"\nFROM \"员工 表\"\nWHERE \"部门 ID\" = 'D01';") == std::string::npos ||
      rFull.sql.find("INTERSECT\nSELECT department_id") == std::string::npos ||
      rFull.sql.find("EXCEPT\nSELECT 'D99'") == std::string::npos) {
    std::cerr << "Full script isolation failed:\n" << rFull.sql << "\n";
    assert(false);
  }
  const auto rFull2 = cst::formatSqlPreferred(Dialect::Oracle, rFull.sql, nav, dmOpts);
  if (!rFull2.ok() || rFull2.sql != rFull.sql) {
    std::cerr << "Full script NOT idempotent!\n--- Pass 1 ---\n" << rFull.sql
              << "\n--- Pass 2 ---\n" << rFull2.sql << "\n";
    assert(false);
  }

  // Range formatting isolation: selecting #48 in a script containing #47 formats only #48 cleanly
  const std::string s48 = "select \"员工 编号\" from \"员工 表\" where \"部门 ID\"='D01';";
  const std::string s49 = "select \"emp-id\" from \"emp-table\" where \"dept-id\"='D01';";
  const std::size_t pos48 = script.find(s48);
  assert(pos48 != std::string::npos);
  const auto rSel48 = cst::formatSqlRangePreferred(
      Dialect::Oracle, script, SourceRange{pos48, pos48 + s48.size()}, nav, dmOpts);
  if (!rSel48.ok() ||
      rSel48.sql.find("SELECT \"员工 编号\"\nFROM \"员工 表\"\nWHERE \"部门 ID\" = 'D01';") == std::string::npos ||
      rSel48.sql.find("select 'unclosed string from dual;") == std::string::npos ||
      rSel48.sql.find(s49) == std::string::npos) {
    std::cerr << "Range format isolation failed:\n" << rSel48.sql << "\n";
    assert(false);
  }

  // Multi-statement range formatting: selecting #48 + #49 formats BOTH statements
  const std::size_t pos49 = script.find(s49);
  assert(pos49 != std::string::npos);
  const auto rSelBoth = cst::formatSqlRangePreferred(
      Dialect::Oracle, script, SourceRange{pos48, pos49 + s49.size()}, nav, dmOpts);
  if (!rSelBoth.ok() ||
      rSelBoth.sql.find("SELECT \"员工 编号\"\nFROM \"员工 表\"\nWHERE \"部门 ID\" = 'D01';") == std::string::npos ||
      rSelBoth.sql.find("SELECT \"emp-id\"\nFROM \"emp-table\"\nWHERE \"dept-id\" = 'D01';") == std::string::npos ||
      rSelBoth.sql.find("select 'unclosed string from dual;") == std::string::npos) {
    std::cerr << "Multi-statement range format failed:\n" << rSelBoth.sql << "\n";
    assert(false);
  }
}

void checkRecursiveTreeFormatterCases() {
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;
  const FormatStyle nav = formatPreset("Navicat");

  // Nested COUNT(CASE ... END) / MAX(CASE ... END) inside multi-CTE + CONNECT BY
  const std::string cteSql =
      "WITH dept_tree AS ("
      "SELECT department_id, department_name, parent_id FROM departments "
      "START WITH parent_id IS NULL CONNECT BY PRIOR department_id = parent_id"
      "), emp_stats AS ("
      "SELECT e.dept_id, "
      "COUNT(CASE WHEN e.salary < 3000 THEN 1 END) AS low_cnt, "
      "COUNT(CASE WHEN e.salary BETWEEN 3000 AND 9999 THEN 1 END) AS mid_cnt, "
      "MAX(CASE WHEN e.rn = 1 THEN e.employee_name END) AS top1_emp "
      "FROM employees e GROUP BY e.dept_id"
      ") SELECT * FROM dept_tree dt JOIN emp_stats es ON dt.department_id = es.dept_id;";
  const auto rCte = cst::formatSqlPreferred(Dialect::Oracle, cteSql, nav, dmOpts);
  if (!rCte.ok() ||
      rCte.sql.find("        COUNT(CASE\n                  WHEN e.salary < 3000 THEN 1\n              END) AS low_cnt,") == std::string::npos ||
      rCte.sql.find("        MAX(CASE\n                WHEN e.rn = 1 THEN e.employee_name\n            END) AS top1_emp") == std::string::npos) {
    std::cerr << "Recursive CTE/CASE layout unexpected:\n" << rCte.sql << "\n";
    assert(false);
  }
  assert(cst::formatSqlPreferred(Dialect::Oracle, rCte.sql, nav, dmOpts).sql == rCte.sql);

  // Preset idempotency on the same complex query
  for (const char *presetName : {"Navicat", "DataGrip", "PgFormatter", "Compact", "River"}) {
    const FormatStyle p = formatPreset(presetName);
    const auto p1 = cst::formatSqlPreferred(Dialect::Oracle, cteSql, p, dmOpts);
    assert(p1.ok());
    const auto p2 = cst::formatSqlPreferred(Dialect::Oracle, p1.sql, p, dmOpts);
    assert(p2.ok() && p2.sql == p1.sql);
  }
}

void checkBlankLinesBetweenStatementsDefault() {
  FormatStyle defStyle;
  assert(defStyle.blankLinesBetweenStatements == 1);

  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;

  // 1. Tier 1 healthy multi-statement SQL (no comment, leading comment, trailing comment).
  const std::string t1NoComment = "select 1 from dual; select 2 from dual;";
  const auto r1a = cst::formatSqlPreferred(Dialect::Oracle, t1NoComment, defStyle, dmOpts);
  assert(r1a.ok() && r1a.sql == "SELECT 1\nFROM dual;\n\nSELECT 2\nFROM dual;");
  assert(cst::formatSqlPreferred(Dialect::Oracle, r1a.sql, defStyle, dmOpts).sql == r1a.sql);

  const std::string t1LeadComment = "select 1 from dual;\n-- next\nselect 2 from dual;";
  const auto r1b = cst::formatSqlPreferred(Dialect::Oracle, t1LeadComment, defStyle, dmOpts);
  assert(r1b.ok() && r1b.sql == "SELECT 1\nFROM dual;\n\n-- next\nSELECT 2\nFROM dual;");
  assert(cst::formatSqlPreferred(Dialect::Oracle, r1b.sql, defStyle, dmOpts).sql == r1b.sql);

  const std::string t1TrailComment = "select 1 from dual; -- tail\n-- next\nselect 2 from dual;";
  const auto r1c = cst::formatSqlPreferred(Dialect::Oracle, t1TrailComment, defStyle, dmOpts);
  assert(r1c.ok() && r1c.sql == "SELECT 1\nFROM dual;\n\n-- tail\n-- next\nSELECT 2\nFROM dual;");
  assert(cst::formatSqlPreferred(Dialect::Oracle, r1c.sql, defStyle, dmOpts).sql == r1c.sql);

  // 2. Tier 3 recovery multi-statement SQL (full-width punctuation + leading/trailing comments).
  const std::string t3Mixed =
      "-- 31\nselect employee_id from employees where (dept_id＝'D01'）and salary>3000;\n"
      "-- 32\nselect \"名字\" from employees where employee_name=\"张三\";\n"
      "-- 33\nselect 'C:\\path\\' || employee_name from employees; -- tail\n"
      "-- 34\nselect 1 from dual;";
  const auto r3 = cst::formatSqlPreferred(Dialect::Oracle, t3Mixed, defStyle, dmOpts);
  assert(r3.ok());
  assert(r3.sql.find(";\n\n-- 32\n") != std::string::npos);
  assert(r3.sql.find(";\n\n-- 33\n") != std::string::npos);
  assert(r3.sql.find("; -- tail\n\n-- 34\n") != std::string::npos || r3.sql.find(";\n\n-- tail\n-- 34\n") != std::string::npos);
  assert(r3.sql.find("\n\n\n") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, r3.sql, defStyle, dmOpts).sql == r3.sql);

  // 3. Configurable 0 and 2 blank lines (even when maxEmptyLines == 1).
  FormatStyle zeroStyle = defStyle;
  zeroStyle.blankLinesBetweenStatements = 0;
  const auto z1 = cst::formatSqlPreferred(Dialect::Oracle, t1NoComment, zeroStyle, dmOpts);
  assert(z1.ok() && z1.sql == "SELECT 1\nFROM dual;\nSELECT 2\nFROM dual;");
  const auto z3 = cst::formatSqlPreferred(Dialect::Oracle, t3Mixed, zeroStyle, dmOpts);
  assert(z3.ok() && z3.sql.find("\n\n") == std::string::npos);

  FormatStyle twoStyle = defStyle;
  twoStyle.blankLinesBetweenStatements = 2;
  twoStyle.maxEmptyLines = 1;
  const auto w1 = cst::formatSqlPreferred(Dialect::Oracle, t1NoComment, twoStyle, dmOpts);
  assert(w1.ok() && w1.sql == "SELECT 1\nFROM dual;\n\n\nSELECT 2\nFROM dual;");
  const auto w3 = cst::formatSqlPreferred(Dialect::Oracle, t3Mixed, twoStyle, dmOpts);
  assert(w3.ok() && w3.sql.find(";\n\n\n-- 32\n") != std::string::npos);
  assert(w3.sql.find("; -- tail\n\n\n-- 34\n") != std::string::npos || w3.sql.find(";\n\n\n-- tail\n-- 34\n") != std::string::npos);

  // 4. PL/SQL routine terminator '/' stays directly below END; with 1 blank line after '/'.
  const std::string routineAndSelect =
      "CREATE OR REPLACE FUNCTION f_gap RETURN NUMBER AS\n"
      "  v NUMBER := 1;\n"
      "BEGIN\n"
      "  RETURN v;\n"
      "END;\n"
      "/\n"
      "SELECT 1 FROM dual;";
  const auto rs = cst::formatSqlPreferred(Dialect::Oracle, routineAndSelect, defStyle, dmOpts);
  assert(rs.ok());
  assert(rs.sql.find("END;\n/\n\nSELECT 1") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::Oracle, rs.sql, defStyle, dmOpts).sql == rs.sql);
}

void checkAtAccountAndLinkSpacing() {
  const std::string userViewSql =
      "CREATE ALGORITHM=UNDEFINED DEFINER=`root`@`%` SQL SECURITY DEFINER VIEW `OBJECT_NAME` AS "
      "select `AAA`.`ID` AS `ID`,`AAA`.`NAME` AS `NAME`,`AAA`.`AGE` AS `AGE` from `AAA`";
  for (const auto *preset : {"", "Readable", "Compact", "Expanded"}) {
    const FormatStyle style = (*preset == '\0') ? FormatStyle{} : formatPreset(preset);
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, userViewSql, style);
    assert(r.ok());
    assert(r.sql.find("`root`@`%`") != std::string::npos);
    assert(r.sql.find("`root` @ `%`") == std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::MySQL, r.sql, style).sql == r.sql);
  }

  // Spaced MySQL definer & account specifications
  const auto fnRes = cst::formatSqlPreferred(
      Dialect::MySQL,
      "CREATE DEFINER = `root` @ `localhost` FUNCTION f() RETURNS INT DETERMINISTIC RETURN 1;",
      FormatStyle{});
  assert(fnRes.ok() && fnRes.sql.find("`root`@`localhost`") != std::string::npos);
  assert(fnRes.sql.find("`root` @ `localhost`") == std::string::npos);

  const auto viewRes = cst::formatSqlPreferred(
      Dialect::MySQL,
      "CREATE DEFINER = 'admin' @ 'localhost' VIEW v AS SELECT 1;",
      FormatStyle{});
  assert(viewRes.ok() && viewRes.sql.find("'admin'@'localhost'") != std::string::npos);

  const auto grantRes = cst::formatSqlPreferred(
      Dialect::MySQL,
      "GRANT SELECT ON *.* TO root@localhost, 'app'@'%', `svc`@'127.0.0.1';",
      FormatStyle{});
  assert(grantRes.ok());
  assert(grantRes.sql.find("root@localhost") != std::string::npos);
  assert(grantRes.sql.find("'app'@'%'") != std::string::npos);
  assert(grantRes.sql.find("`svc`@'127.0.0.1'") != std::string::npos);

  // Recovery-mode malformed SQL keeps account spec intact
  const auto recRes = cst::formatSqlPreferred(
      Dialect::MySQL,
      "CREATE ALGORITHM=UNDEFINED DEFINER=`root`@`%` SQL SECURITY DEFINER VIEW `v` AS SELECT a，b FROM t；",
      FormatStyle{});
  assert(recRes.ok());
  assert(recRes.sql.find("`root`@`%`") != std::string::npos);
  assert(recRes.sql.find("`root` @ `%`") == std::string::npos);

  // Oracle DBLink keeps @ compact
  const auto oraRes = cst::formatSqlPreferred(
      Dialect::Oracle, "SELECT * FROM emp@remote_db;", FormatStyle{});
  assert(oraRes.ok() && oraRes.sql.find("emp@remote_db") != std::string::npos);

  // PostgreSQL unary and spaced binary @ operators keep spaces
  const auto pgUnary = cst::formatSqlPreferred(
      Dialect::PostgreSQL, "SELECT @ -5;", FormatStyle{});
  assert(pgUnary.ok() && pgUnary.sql.find("@ -5") != std::string::npos);

  const auto pgBinary = cst::formatSqlPreferred(
      Dialect::PostgreSQL, "SELECT p @ b FROM geom;", FormatStyle{});
  assert(pgBinary.ok() && pgBinary.sql.find("p @ b") != std::string::npos);
}

void checkViewBodyNewLineAndMysqlOffset() {
  const FormatStyle style{};
  const auto checkViewCase = [&](Dialect d, const std::string &sql, const std::string &expectedAfter) {
    const auto r = cst::formatSqlPreferred(d, sql, style);
    assert(r.ok());
    assert(r.sql.find(expectedAfter) != std::string::npos);
    assert(cst::formatSqlPreferred(d, r.sql, style).sql == r.sql);
  };
  checkViewCase(Dialect::MySQL, "CREATE VIEW v AS SELECT id, name FROM users;", "AS\nSELECT");
  checkViewCase(Dialect::MySQL,
                "CREATE OR REPLACE VIEW v AS WITH cte AS (SELECT id FROM users) SELECT * FROM cte;",
                "AS\nWITH");
  checkViewCase(Dialect::PostgreSQL,
                "CREATE MATERIALIZED VIEW mv AS SELECT id FROM users;",
                "AS\nSELECT");
  checkViewCase(Dialect::MySQL,
                "CREATE VIEW v AS (SELECT 1 UNION SELECT 2);",
                "AS\n(");
  checkViewCase(Dialect::Oracle, "CREATE VIEW v IS SELECT 1;", "IS\nSELECT");

  // Long MySQL view header (>6 tokens before VIEW) preserves `root`@`%` and breaks after AS
  const std::string userViewSql =
      "CREATE ALGORITHM=UNDEFINED DEFINER=`root`@`%` SQL SECURITY DEFINER VIEW `OBJECT_NAME` AS "
      "select `AAA`.`ID` AS `ID`,`AAA`.`NAME` AS `NAME`,`AAA`.`AGE` AS `AGE` from `AAA`";
  const auto uv = cst::formatSqlPreferred(Dialect::MySQL, userViewSql, style);
  assert(uv.ok());
  assert(uv.sql.find("`root`@`%`") != std::string::npos);
  assert(uv.sql.find("AS\nSELECT") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, uv.sql, style).sql == uv.sql);

  // MySQL unquoted column named Offset must not break like a pagination clause
  const std::string offsetDdl =
      "CREATE TABLE MyTable (Id binary(16) NOT NULL, Offset int(11) DEFAULT NULL);\n"
      "SELECT Id, Offset from MyTable;";
  const auto offFmt = cst::formatSqlPreferred(Dialect::MySQL, offsetDdl, style);
  assert(offFmt.ok());
  assert(offFmt.sql.find("Id, Offset") != std::string::npos);
  assert(offFmt.sql.find(",\nOffset FROM") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, offFmt.sql, style).sql == offFmt.sql);

  // Real pagination OFFSET continues to format as a clause break
  const std::string pageSql =
      "SELECT Id, Offset FROM MyTable WHERE Offset > 0 ORDER BY Offset LIMIT 10 OFFSET 5;";
  const auto pageFmt = cst::formatSqlPreferred(Dialect::MySQL, pageSql, style);
  assert(pageFmt.ok());
  assert(pageFmt.sql.find("Id, Offset") != std::string::npos);
  assert(pageFmt.sql.find("\nOFFSET 5") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::MySQL, pageFmt.sql, style).sql == pageFmt.sql);
}

void checkPgRaiseTriggerMatViewAndCreateOrReplace() {
  const FormatStyle readable = compiler::formatPreset("Readable");
  const FormatStyle pgFmt = compiler::formatPreset("PgFormatter");
  const FormatStyle expanded = compiler::formatPreset("Expanded");
  const FormatStyle navicat = compiler::formatPreset("Navicat");
  const FormatStyle oneLine = compiler::formatPreset("OneLine");

  // 1. RAISE EXCEPTION stays on one line while real EXCEPTION handler blocks still break & indent
  const std::string raiseFn =
      "CREATE OR REPLACE FUNCTION fn_check_stock(v_stock integer) RETURNS void LANGUAGE plpgsql AS $$\n"
      "BEGIN\n"
      "  IF v_stock < 1 THEN\n"
      "    RAISE EXCEPTION '库存不足，当前库存: %', v_stock;\n"
      "  END IF;\n"
      "EXCEPTION\n"
      "  WHEN OTHERS THEN\n"
      "    RAISE EXCEPTION '处理失败: %', SQLERRM;\n"
      "END;\n"
      "$$;";
  for (const FormatStyle *st : {&readable, &pgFmt, &expanded, &navicat}) {
    const auto r = cst::formatSqlPreferred(Dialect::PostgreSQL, raiseFn, *st);
    assert(r.ok());
    assert(r.sql.find("RAISE EXCEPTION '库存不足，当前库存: %', v_stock;") != std::string::npos);
    assert(r.sql.find("RAISE EXCEPTION '处理失败: %', SQLERRM;") != std::string::npos);
    assert(r.sql.find("RAISE\n") == std::string::npos);
    assert(r.sql.find("\nEXCEPTION\n") != std::string::npos);
    assert(r.sql.find("WHEN OTHERS THEN") != std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, r.sql, *st).sql == r.sql);
  }

  // 2. PostgreSQL CREATE CONSTRAINT TRIGGER and multi-event CREATE OR REPLACE TRIGGER wrap cleanly
  const std::string constraintTrig =
      "CREATE CONSTRAINT TRIGGER trg_order_deferred_check AFTER INSERT ON public.tb_order "
      "DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION trg_fn_deferred_check_order();";
  const auto ctPg = cst::formatSqlPreferred(Dialect::PostgreSQL, constraintTrig, pgFmt);
  assert(ctPg.ok());
  assert(ctPg.sql.find("CREATE CONSTRAINT TRIGGER trg_order_deferred_check\n    AFTER INSERT ON public.tb_order\n    DEFERRABLE INITIALLY DEFERRED\n    FOR EACH ROW\n    EXECUTE FUNCTION trg_fn_deferred_check_order();") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, ctPg.sql, pgFmt).sql == ctPg.sql);

  const std::string multiEventTrig =
      "CREATE OR REPLACE TRIGGER trg_audit AFTER INSERT OR UPDATE OR DELETE ON public.tb_order "
      "FOR EACH ROW WHEN (NEW.amount > 0 OR OLD.amount > 0) EXECUTE FUNCTION fn_audit();";
  for (const FormatStyle *st : {&readable, &pgFmt, &navicat}) {
    const auto mt = cst::formatSqlPreferred(Dialect::PostgreSQL, multiEventTrig, *st);
    assert(mt.ok());
    assert(mt.sql.find("CREATE OR REPLACE TRIGGER trg_audit") != std::string::npos);
    assert(mt.sql.find("AFTER INSERT OR UPDATE OR DELETE ON public.tb_order") != std::string::npos);
    assert(mt.sql.find("FOR EACH ROW") != std::string::npos);
    const std::string expectedFn = (st == &navicat) ? "EXECUTE FUNCTION FN_AUDIT();"
                                                    : "EXECUTE FUNCTION fn_audit();";
    assert(mt.sql.find(expectedFn) != std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, mt.sql, *st).sql == mt.sql);
  }
  const auto ctOne = cst::formatSqlPreferred(Dialect::PostgreSQL, constraintTrig, oneLine);
  assert(ctOne.ok() && ctOne.sql.find('\n') == std::string::npos);

  // 3. PostgreSQL CREATE MATERIALIZED VIEW wraps long column list and breaks USING/TABLESPACE/AS/WITH NO DATA
  const std::string matView =
      "CREATE MATERIALIZED VIEW \"public\".\"mv_customer_order_stat\" "
      "(\"customer_id\", \"customer_name\", \"order_count\", \"total_amount\", \"last_order_time\") "
      "USING \"heap\" TABLESPACE \"pg_default\" AS "
      "SELECT customer_id, customer_name, COUNT(*), SUM(amount), MAX(created_at) "
      "FROM orders GROUP BY customer_id, customer_name WITH NO DATA;";
  const auto mvPg = cst::formatSqlPreferred(Dialect::PostgreSQL, matView, pgFmt);
  assert(mvPg.ok());
  assert(mvPg.sql.find("CREATE MATERIALIZED VIEW \"public\".\"mv_customer_order_stat\" (\n"
                       "    \"customer_id\",\n"
                       "    \"customer_name\",\n"
                       "    \"order_count\",\n"
                       "    \"total_amount\",\n"
                       "    \"last_order_time\"\n"
                       ")\n"
                       "USING \"heap\"\n"
                       "TABLESPACE \"pg_default\"\n"
                       "AS\n"
                       "SELECT") != std::string::npos);
  assert(mvPg.sql.find("\nWITH NO DATA;") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, mvPg.sql, pgFmt).sql == mvPg.sql);

  const std::string shortView = "CREATE VIEW v (a, b) AS SELECT 1, 2;";
  FormatStyle fitCols = readable;
  fitCols.ddlColumns = ListLayout::Fit;
  const auto svFit = cst::formatSqlPreferred(Dialect::PostgreSQL, shortView, fitCols);
  assert(svFit.ok());
  assert(svFit.sql.find("CREATE VIEW v (a, b) AS\nSELECT 1, 2;") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, svFit.sql, fitCols).sql == svFit.sql);
  const auto svRead = cst::formatSqlPreferred(Dialect::PostgreSQL, shortView, readable);
  assert(svRead.ok());
  assert(svRead.sql.find("CREATE VIEW v (\n  a,\n  b\n)\nAS\nSELECT 1, 2;") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::PostgreSQL, svRead.sql, readable).sql == svRead.sql);

  // 4. CREATE OR REPLACE must never break at OR under Leading or Trailing boolean operator styles
  const std::string createOrView =
      "CREATE OR REPLACE VIEW v AS SELECT 1 FROM t WHERE a = 1 OR b = 2;";
  const std::string createOrReplaceFn =
      "CREATE OR REPLACE VIEW v2 AS SELECT 1 FROM t WHERE x = 1 OR REPLACE(y, 'a', 'b') = 'c';";
  for (const auto pos : {compiler::BooleanOperatorPosition::Leading,
                         compiler::BooleanOperatorPosition::Trailing}) {
    FormatStyle st = readable;
    st.breakBeforeBooleanOperators = true;
    st.booleanOperatorPosition = pos;
    const auto r1 = cst::formatSqlPreferred(Dialect::PostgreSQL, createOrView, st);
    assert(r1.ok());
    assert(r1.sql.find("CREATE OR REPLACE VIEW v AS") != std::string::npos);
    assert(r1.sql.find("CREATE\n") == std::string::npos);
    assert(r1.sql.find(pos == compiler::BooleanOperatorPosition::Leading ? "\n  OR b = 2" : "OR\n  b = 2") != std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, r1.sql, st).sql == r1.sql);

    const auto r2 = cst::formatSqlPreferred(Dialect::PostgreSQL, createOrReplaceFn, st);
    assert(r2.ok());
    assert(r2.sql.find("CREATE OR REPLACE VIEW v2 AS") != std::string::npos);
    assert(r2.sql.find(pos == compiler::BooleanOperatorPosition::Leading ? "\n  OR REPLACE(" : "OR\n  REPLACE(") != std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, r2.sql, st).sql == r2.sql);
  }
}

void checkSqliteTriggerInsertValuesIndent() {
  const std::string sql =
      "CREATE TRIGGER trg_orders_after_update_status\n"
      "AFTER UPDATE OF status ON orders\n"
      "WHEN OLD.status IS NOT NEW.status\n"
      "BEGIN\n"
      "INSERT INTO audit_log(table_name, action, row_id) VALUES ('orders', 'STATUS:' || OLD.status || '->' || NEW.status, NEW.id);\n"
      "END";

  compiler::FormatStyle indented;
  indented.indentWidth = 4;
  indented.continuationIndentWidth = 4;
  indented.clauseBodyStyle = compiler::ClauseBodyStyle::NewLineIndented;
  const auto r1 = cst::formatSqlPreferred(Dialect::SQLite, sql, indented);
  assert(r1.ok());
  assert(r1.sql.find("\n    INSERT ") != std::string::npos);
  assert(r1.sql.find("\n    VALUES\n") != std::string::npos);
  assert(r1.sql.find("\nVALUES") == std::string::npos);
  assert(r1.sql.find("\n        ('orders'") != std::string::npos);
  assert(r1.sql.find("\nEND") != std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::SQLite, r1.sql, indented).sql == r1.sql);

  compiler::FormatStyle def;
  const auto r2 = cst::formatSqlPreferred(Dialect::SQLite, sql, def);
  assert(r2.ok());
  assert(r2.sql.find("\nVALUES") == std::string::npos);
  assert(r2.sql.find("\n('orders'") == std::string::npos);
  assert(cst::formatSqlPreferred(Dialect::SQLite, r2.sql, def).sql == r2.sql);
}

void checkLineCommentWrapAndStandalone() {
  const std::string oracleSql =
      "SELECT '&dn', b.dept_name 科室, to_char(a.discharge_date_time, 'yyyy') 年份, "
      "count(DISTINCT a.patient_id || a.visit_id) 质控护士或责任护士首页数 "
      "FROM pat_visit a "
      "JOIN dept_dict b ON a.dept_discharge_from = b.dept_code --and a.dept_discharge_from = '10701'\n"
      "WHERE a.discharge_date_time >= DATE '&start' "
      "AND a.discharge_date_time < DATE '&end' "
      "AND (a.nurse_of_control_quality IN ('&dn', '&d1', '&d2') OR a.duty_nurse IN ('&dn', '&d1', '&d2')) "
      "--and (a.dept_discharge_from in (select dept_code from dept_dict where dept_name like'神经%' ) or a.dept_admission_to in (select dept_code from dept_dict where dept_name like'神经%' ))\n"
      "GROUP BY b.dept_name, to_char(a.discharge_date_time, 'yyyy') "
      "ORDER BY to_char(a.discharge_date_time, 'yyyy'), b.dept_name;";

  for (const FormatStyle &st : {FormatStyle{}, formatPreset("Navicat")}) {
    const std::string expectedIndent(st.continuationIndentWidth, ' ');
    const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, oracleSql, st);
    assert(r1.ok());
    assert(r1.sql.find("b.dept_code --and a.dept_discharge_from = '10701'") != std::string::npos);
    assert(r1.sql.find("\n" + expectedIndent + "--and (a.dept_discharge_from in (select dept_code") != std::string::npos);
    assert(r1.sql.find(")) --and (a.dept_discharge_from") == std::string::npos);
    assert(r1.sql.find("\nGROUP BY") != std::string::npos);
    const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, st);
    if (!r2.ok() || r2.sql != r1.sql) {
      std::cerr << "Line comment wrap not idempotent:\n--- R1 ---\n"
                << r1.sql << "\n--- R2 ---\n" << r2.sql << "\n";
      assert(false);
    }
  }

  // Standalone line comment before next item must not be pulled onto previous line.
  {
    const std::string standaloneSql =
        "SELECT\n"
        "    a,\n"
        "    -- note for b\n"
        "    b\n"
        "FROM t;";
    FormatStyle st;
    st.selectList = ListLayout::Vertical;
    const auto r1 = cst::formatSqlPreferred(Dialect::PostgreSQL, standaloneSql, st);
    assert(r1.ok());
    assert(r1.sql.find("a, -- note for b") == std::string::npos);
    assert(r1.sql.find("\n" + std::string(st.indentWidth, ' ') + "-- note for b\n") != std::string::npos);
    assert(cst::formatSqlPreferred(Dialect::PostgreSQL, r1.sql, st).sql == r1.sql);
  }

  // Tier 2 layout engine wraps over-long trailing line comments exceeding columnLimit.
  {
    FormatStyle st;
    st.columnLimit = 100;
    const std::string tier2Sql =
        "SELECT a, b FROM t "
        "JOIN u ON t.id = u.id -- short\n"
        "WHERE t.a = 1 AND t.b = 2 AND t.c = 3 -- this is a very long trailing comment that exceeds the configured column limit by quite a lot\n"
        "GROUP BY a, b;";
    const auto r1 = compiler::formatSql(Dialect::PostgreSQL, tier2Sql, st);
    assert(r1.ok());
    assert(r1.sql.find("u.id -- short") != std::string::npos);
    assert(r1.sql.find("\n" + std::string(st.continuationIndentWidth, ' ') + "-- this is a very long trailing comment") != std::string::npos);
    const auto r2 = compiler::formatSql(Dialect::PostgreSQL, r1.sql, st);
    assert(r2.ok() && r2.sql == r1.sql);
  }
}

void checkCstFormatSqlRange() {
  // 1. Empty / inverted / out-of-bounds selections return source verbatim.
  const std::string sample = "select a,b from t1;\nselect x,y from t2 where x=1 and y=2;\n";
  assert(cst::formatSqlRange(Dialect::PostgreSQL, "", {0, 0}).empty());
  assert(cst::formatSqlRange(Dialect::PostgreSQL, sample, {0, 0}) == sample);
  assert(cst::formatSqlRange(Dialect::PostgreSQL, sample, {5, 5}) == sample);
  assert(cst::formatSqlRange(Dialect::PostgreSQL, sample, {10, 5}) == sample);
  assert(cst::formatSqlRange(Dialect::PostgreSQL, sample, {sample.size() + 10, sample.size() + 20}) == sample);

  // 2. Clamped out-of-bounds end formats valid overlapping statements.
  const std::size_t stmt2Pos = sample.find("select x");
  const std::string clampedOut =
      cst::formatSqlRange(Dialect::PostgreSQL, sample, {stmt2Pos, sample.size() + 100});
  assert(clampedOut.find("select a,b from t1;\n") == 0);
  assert(clampedOut.find("SELECT") != std::string::npos);
  assert(clampedOut.back() == '\n');

  // 3. Selection inside comments/whitespace between statements leaves SQL untouched.
  const std::string commented =
      "-- leading comment\nselect a,b from t1;\n/* gap comment */\nselect c,d from t2;\n-- trailing comment\n";
  const std::size_t gapPos = commented.find("/* gap comment */");
  assert(cst::formatSqlRange(Dialect::PostgreSQL, commented, {gapPos, gapPos + 17}) == commented);

  // 4. Multi-statement selection preserves prefix/suffix statements & comments verbatim.
  const std::string fourStmt =
      "-- lead\nselect a,b from t1;\nselect c,d from t2;\nselect e,f from t3;\nselect g,h from t4; -- tail";
  const std::size_t s2 = fourStmt.find("select c");
  const std::size_t s3End = fourStmt.find("t3;") + 3;
  const std::string multiFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, fourStmt, {s2 + 2, s3End - 4});
  assert(multiFmt.find("-- lead\nselect a,b from t1;\n") == 0);
  assert(multiFmt.find("\nselect g,h from t4; -- tail") != std::string::npos);
  assert(multiFmt.find("SELECT c, d") != std::string::npos);
  assert(multiFmt.find("SELECT e, f") != std::string::npos);

  // 5. Single-clause selection snaps to minimal enclosing clause node and keeps
  //    surrounding clauses and base indentation verbatim.
  const std::string clauseSql =
      "select a,b\nfrom t1\n  where x=1 and y=2\norder by a;";
  const std::size_t predPos = clauseSql.find("x=1");
  const std::string clauseFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, clauseSql, {predPos, predPos + 3});
  assert(clauseFmt.find("select a,b\nfrom t1\n  ") == 0);
  assert(clauseFmt.find("\norder by a;") != std::string::npos);
  assert(clauseFmt.find("WHERE x = 1") != std::string::npos);
  assert(clauseFmt.find("  AND y = 2") != std::string::npos);
  // Multi-line continuation inside indented clause inherits the 2-space base indent.
  assert(clauseFmt.find("\n    AND y = 2") != std::string::npos ||
         clauseFmt.find("\n  AND y = 2") != std::string::npos);

  // 6. Never cuts inside a token or string literal; snaps to minimal enclosing clause.
  const std::string tokSql = "select employee_name from emp where status='active';";
  const std::size_t midTok = tokSql.find("_name");
  const std::string tokFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, tokSql, {midTok, midTok + 5});
  assert(tokFmt == "SELECT employee_name from emp where status='active';");
  const std::size_t midLit = tokSql.find("ive");
  const std::string litFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, tokSql, {midLit, midLit + 3});
  assert(litFmt == "select employee_name from emp WHERE status = 'active';");

  // 7. Leading and trailing comments attached to a selected statement stay verbatim.
  const std::string edged =
      "-- keep lead\nselect a,b from t1 where x=1; -- keep tail\n";
  const std::size_t inner = edged.find("from t1");
  const std::string edgedFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, edged, {inner, inner + 4});
  assert(edgedFmt.find("-- keep lead\n") == 0);
  assert(edgedFmt.find(" -- keep tail\n") != std::string::npos);
  assert(edgedFmt.find("FROM t1") != std::string::npos);

  // 8. Error statement stays verbatim when bestEffortOnSyntaxError is false.
  const std::string broken = "select from where (((;\n";
  compiler::FormatOptions strictOpts;
  strictOpts.bestEffortOnSyntaxError = false;
  assert(cst::formatSqlRange(Dialect::PostgreSQL, broken, {0, broken.size()}, strictOpts) == broken);

  // 9. CRLF line endings stay intact.
  const std::string crlf = "select a,b from t1;\r\nselect x,y from t2 where x=1;\r\n";
  const std::size_t crlfS2 = crlf.find("select x");
  const std::string crlfFmt =
      cst::formatSqlRange(Dialect::PostgreSQL, crlf, {crlfS2, crlf.size()});
  assert(crlfFmt.find("select a,b from t1;\r\n") == 0);
  assert(crlfFmt.find("\r\n") != std::string::npos);
  assert(crlfFmt.find("SELECT") != std::string::npos);
}

void checkFmtOffOnDirectives() {
  const std::string sql =
      "select a,b from t1;\n"
      "-- fmt: off\n"
      "select   ugly  ,  spacing   from   t2   where   x=1;\n"
      "-- fmt: on\n"
      "select c,d from t3;\n";
  const auto r1 = cst::formatSqlPreferred(Dialect::PostgreSQL, sql, FormatStyle{});
  assert(r1.ok());
  assert(r1.sql.find("select   ugly  ,  spacing   from   t2   where   x=1;\n") != std::string::npos);
  assert(r1.sql.find("SELECT") != std::string::npos);
  assert(r1.sql.find("FROM t1") != std::string::npos);
  assert(r1.sql.find("FROM t3") != std::string::npos);

  const auto r2 = cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, sql, FormatStyle{});
  assert(r2.ok);
  assert(r2.sql.find("select   ugly  ,  spacing   from   t2   where   x=1;\n") != std::string::npos);

  // Block comment form /* fmt: off */ ... /* fmt: on */
  const std::string blk =
      "select a from t1;\n"
      "/* fmt: off */\n"
      "select   x,y   from   t2;\n"
      "/* fmt: on */\n"
      "select b from t3;\n";
  const auto r3 = cst::formatSqlPreferred(Dialect::PostgreSQL, blk, FormatStyle{});
  assert(r3.ok());
  assert(r3.sql.find("select   x,y   from   t2;\n") != std::string::npos);
}

void checkTriggerAndUpdateCaseAlignment() {
  // 1. User's trigger SQL: CASE aligns WHEN/END to CASE column, no spurious = padding.
  const std::string trgSql =
      "CREATE TRIGGER trg_test AFTER INSERT ON test FOR EACH ROW\n"
      "BEGIN\n"
      "    UPDATE test\n"
      "    SET\n"
      "        somecol = CASE\n"
      "            WHEN 1 = 1 THEN 42\n"
      "        END;\n"
      "END";
  const std::string expected4 =
      "CREATE TRIGGER trg_test AFTER INSERT ON test FOR EACH ROW\n"
      "BEGIN\n"
      "    UPDATE test\n"
      "    SET\n"
      "        somecol = CASE\n"
      "                      WHEN 1 = 1 THEN 42\n"
      "                  END;\n"
      "END";
  for (const auto *preset : {"Navicat", "Expanded", "DataGrip", "PgFormatter"}) {
    const FormatStyle st = formatPreset(preset);
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, trgSql, st);
    if (!r.ok() || r.sql != expected4) {
      std::cerr << "Trigger CASE alignment mismatch for " << preset << ":\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }
  {
    const FormatStyle st = formatPreset("Readable");
    const std::string expected2 =
        "CREATE TRIGGER trg_test AFTER INSERT ON test FOR EACH ROW\n"
        "BEGIN\n"
        "  UPDATE test\n"
        "  SET\n"
        "    somecol = CASE\n"
        "                WHEN 1 = 1 THEN 42\n"
        "              END;\n"
        "END";
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, trgSql, st);
    if (!r.ok() || r.sql != expected2) {
      std::cerr << "Trigger CASE alignment mismatch for Readable:\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }
  {
    const FormatStyle st = formatPreset("OneLine");
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, trgSql, st);
    if (!r.ok() || r.sql.find("UPDATE test SET somecol = CASE WHEN 1 = 1 THEN 42 END;") == std::string::npos) {
      std::cerr << "Trigger CASE OneLine mismatch:\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }

  // 2. Standalone UPDATE: SET stays uppercase, WHEN 1 = 1 has no extra spacing, CASE column aligned.
  const std::string updSql = "UPDATE test SET somecol = CASE WHEN 1 = 1 THEN 42 END;";
  for (const auto *preset : {"Navicat", "DataGrip", "PgFormatter", "Readable"}) {
    const FormatStyle st = formatPreset(preset);
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, updSql, st);
    if (!r.ok() || r.sql.find("SET ") == std::string::npos || r.sql.find("set ") != std::string::npos ||
        r.sql.find("WHEN 1  = 1") != std::string::npos || r.sql.find("WHEN 1 = 1 THEN 42") == std::string::npos) {
      std::cerr << "Standalone UPDATE CASE issue for " << preset << ":\n" << r.sql << "\n";
      assert(false);
    }
    const std::size_t casePos = r.sql.find("CASE");
    const std::size_t whenPos = r.sql.find("WHEN");
    const std::size_t endPos = r.sql.find("END");
    const auto colOf = [&](std::size_t pos) {
      const auto nl = r.sql.rfind('\n', pos);
      return nl == std::string::npos ? pos : pos - nl - 1;
    };
    if (colOf(endPos) != colOf(casePos) || colOf(whenPos) != colOf(casePos) + st.indentWidth) {
      std::cerr << "Standalone UPDATE CASE column mismatch for " << preset << ":\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }

  // 3. Multi-assignment UPDATE inside trigger: b = 2 restores assignment indent.
  const std::string multiSql =
      "CREATE TRIGGER trg_multi AFTER INSERT ON test FOR EACH ROW\n"
      "BEGIN\n"
      "    UPDATE test\n"
      "    SET longer_column = 1, a = CASE WHEN 1 = 1 THEN 42 ELSE 0 END, b = 2;\n"
      "END";
  {
    const FormatStyle st = formatPreset("Navicat");
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, multiSql, st);
    if (!r.ok()) { assert(false); }
    const std::size_t casePos = r.sql.find("CASE");
    const std::size_t whenPos = r.sql.find("WHEN");
    const std::size_t elsePos = r.sql.find("ELSE");
    const std::size_t endPos = r.sql.find("END,");
    const auto colOf = [&](std::size_t pos) {
      const auto nl = r.sql.rfind('\n', pos);
      return nl == std::string::npos ? pos : pos - nl - 1;
    };
    if (casePos == std::string::npos || whenPos == std::string::npos ||
        elsePos == std::string::npos || endPos == std::string::npos ||
        colOf(endPos) != colOf(casePos) || colOf(whenPos) != colOf(casePos) + st.indentWidth ||
        colOf(elsePos) != colOf(casePos) + st.indentWidth ||
        r.sql.find("\n        b = 2;") == std::string::npos) {
      std::cerr << "Multi-assignment trigger CASE mismatch:\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }

  // 4. Nested CASE after THEN: inner aligns to inner CASE, outer ELSE/END align to outer CASE.
  const std::string nestedSql =
      "UPDATE test SET somecol = CASE WHEN a = 1 THEN CASE WHEN b = 2 THEN 3 ELSE 4 END ELSE 5 END;";
  {
    const FormatStyle st = formatPreset("Navicat");
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, nestedSql, st);
    if (!r.ok()) { assert(false); }
    const auto colOf = [&](std::size_t pos) {
      const auto nl = r.sql.rfind('\n', pos);
      return nl == std::string::npos ? pos : pos - nl - 1;
    };
    const std::size_t outerCase = r.sql.find("CASE");
    const std::size_t innerCase = r.sql.find("CASE", outerCase + 4);
    const std::size_t outerWhen = r.sql.find("WHEN a = 1");
    const std::size_t innerWhen = r.sql.find("WHEN b = 2");
    const std::size_t innerElse = r.sql.find("ELSE 4");
    const std::size_t innerEnd = r.sql.find("END");
    const std::size_t outerElse = r.sql.find("ELSE 5");
    const std::size_t outerEnd = r.sql.find("END;");
    if (outerCase == std::string::npos || innerCase == std::string::npos ||
        colOf(outerWhen) != colOf(outerCase) + st.indentWidth ||
        colOf(outerElse) != colOf(outerCase) + st.indentWidth ||
        colOf(outerEnd) != colOf(outerCase) ||
        colOf(innerWhen) != colOf(innerCase) + st.indentWidth ||
        colOf(innerElse) != colOf(innerCase) + st.indentWidth ||
        colOf(innerEnd) != colOf(innerCase)) {
      std::cerr << "Nested CASE alignment mismatch:\n" << r.sql << "\n";
      assert(false);
    }
    const auto r2 = cst::formatSqlPreferred(Dialect::MySQL, r.sql, st);
    assert(r2.ok() && r2.sql == r.sql);
  }

  // 5-9. Oracle CURSOR IS SELECT CASE, WHERE CASE AND, River, AlignCaseWhen, Recovery CASE
  const std::string curSql =
      "DECLARE\n    CURSOR c_test IS\n    SELECT CASE\n        WHEN 1 = 1 THEN 'Y'\n        ELSE 'N'\n    END AS x\n    FROM DUAL;\n"
      "    l_x VARCHAR2(1);\nBEGIN\n    OPEN c_test;\n    FETCH c_test INTO l_x;\n    CLOSE c_test;\n    dbms_output.put_line(l_x);\nEND;";
  const std::string curExpected =
      "DECLARE\n    CURSOR c_test IS\n        SELECT\n            CASE\n                WHEN 1 = 1 THEN 'Y'\n                ELSE 'N'\n            END AS x\n        FROM DUAL;\n"
      "    l_x VARCHAR2(1);\nBEGIN\n    OPEN c_test;\n    FETCH c_test INTO l_x;\n    CLOSE c_test;\n    dbms_output.put_line(l_x);\nEND;";
  const std::string curExpectedDg =
      "DECLARE\n    CURSOR c_test IS\n        SELECT CASE\n                   WHEN 1 = 1 THEN 'Y'\n                   ELSE 'N'\n               END AS x\n        FROM DUAL;\n"
      "    l_x VARCHAR2(1);\nBEGIN\n    OPEN c_test;\n    FETCH c_test INTO l_x;\n    CLOSE c_test;\n    dbms_output.put_line(l_x);\nEND;";
  auto colOf = [](const std::string &s, std::size_t pos) {
    const auto nl = s.rfind('\n', pos);
    return nl == std::string::npos ? pos : pos - nl - 1;
  };
  {
    const FormatStyle st = formatPreset("Navicat");
    const auto r = cst::formatSqlPreferred(Dialect::Oracle, curSql, st);
    if (!r.ok() || r.sql != curExpected) { std::cerr << "CURSOR IS SELECT CASE (Navicat) mismatch:\n" << r.sql << "\n"; assert(false); }
    assert(cst::formatSqlPreferred(Dialect::Oracle, r.sql, st).sql == r.sql);
    const FormatStyle dg = formatPreset("DataGrip");
    const auto rd = cst::formatSqlPreferred(Dialect::Oracle, curSql, dg);
    if (!rd.ok() || rd.sql != curExpectedDg) { std::cerr << "CURSOR IS SELECT CASE (DataGrip) mismatch:\n" << rd.sql << "\n"; assert(false); }
    assert(cst::formatSqlPreferred(Dialect::Oracle, rd.sql, dg).sql == rd.sql);
  }
  {
    const FormatStyle st = formatPreset("Navicat");
    const auto r = cst::formatSqlPreferred(Dialect::MySQL,
        "CREATE TRIGGER trg_w AFTER INSERT ON test FOR EACH ROW\nBEGIN\n    UPDATE test SET s = 1 WHERE x = CASE WHEN a = 1 AND b = 2 THEN 42 END;\nEND", st);
    const std::size_t wPos = r.sql.find("WHEN a = 1"), aPos = r.sql.find("AND b = 2");
    if (!r.ok() || wPos == std::string::npos || aPos == std::string::npos || colOf(r.sql, aPos) <= colOf(r.sql, wPos)) {
      std::cerr << "WHERE CASE AND indent mismatch:\n" << r.sql << "\n"; assert(false);
    }
  }
  {
    const FormatStyle st = formatPreset("River");
    const auto r = cst::formatSqlPreferred(Dialect::MySQL, updSql, st);
    const std::size_t cPos = r.sql.find("CASE"), wPos = r.sql.find("WHEN"), ePos = r.sql.find("END;");
    if (!r.ok() || colOf(r.sql, ePos) != colOf(r.sql, cPos) || colOf(r.sql, wPos) != colOf(r.sql, cPos) + st.indentWidth) {
      std::cerr << "River CASE indent mismatch:\n" << r.sql << "\n"; assert(false);
    }
    assert(cst::formatSqlPreferred(Dialect::MySQL, r.sql, st).sql == r.sql);
  }
  {
    FormatStyle st = formatPreset("Navicat"); st.alignCaseWhen = true;
    const auto r = cst::formatSqlPreferred(Dialect::Oracle,
        "SELECT CASE WHEN a = 1 THEN CASE WHEN b = 2 THEN 3 ELSE 4 END WHEN long_cond = 9 THEN 5 END, "
        "CASE WHEN 1 = 1 THEN 1 END AS one -- in case of null\nFROM t;", st);
    assert(r.ok() && cst::formatSqlPreferred(Dialect::Oracle, r.sql, st).sql == r.sql);
  }
  {
    FormatOptions recOpts; recOpts.bestEffortOnSyntaxError = true;
    const auto r = cst::formatSqlPreferred(Dialect::MySQL,
        "CREATE TRIGGER trg_bad AFTER INSERT ON test FOR EACH ROW\nBEGIN\n    UPDATE test SET somecol = CASE WHEN 1 = 1 THEN 42 END;\n    SELECT (((;\nEND",
        formatPreset("Navicat"), recOpts);
    const std::size_t cPos = r.sql.find("CASE"), ePos = r.sql.find("END;");
    if (!r.ok() || r.sql.find("THEN 42") == std::string::npos || cPos == std::string::npos || ePos == std::string::npos ||
        colOf(r.sql, ePos) != colOf(r.sql, cPos)) {
      std::cerr << "Recovery CASE mismatch:\n" << r.sql << "\n"; assert(false);
    }
  }
}

void checkPrefixColonSpacing() {
  const std::string trig =
      "CREATE OR REPLACE TRIGGER \"MONDATA\".\"TRI_AA_AEST\" before INSERT OR UPDATE ON AA_AEST FOR EACH ROW\n"
      "BEGIN\n    IF inserting THEN\n        :new.update_time := sysdate;\n    ELSIF updating THEN\n        :new.update_time := sysdate;\n    END IF;\nEND;\n";
  FormatStyle st; st.indentWidth = 4;
  FormatOptions opts; opts.bestEffortOnSyntaxError = true; opts.allowIncompleteParentheses = true;
  for (Dialect d : {Dialect::Oracle, Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer}) {
    const auto res = cst::formatSqlPreferred(d, trig, st, opts);
    assert(res.sql.find(":new.update_time") != std::string::npos && res.sql.find(": new.update_time") == std::string::npos);
  }
  FormatOptions dm = opts; dm.language.extension = SqlExtension::Dameng;
  assert(cst::formatSqlPreferred(Dialect::Oracle, trig, st, dm).sql.find(":new.update_time") != std::string::npos);
  const std::string lbl = "CREATE PROCEDURE p() BEGIN lbl:BEGIN SELECT 1; END; END;";
  const auto lblRes = cst::formatSqlPreferred(Dialect::MySQL, lbl, st, opts);
  assert(lblRes.sql.find("lbl:BEGIN") == std::string::npos);
}

} // namespace

void checkNestedCaseSubqueryAndAnalyticsFormatting();

int main() {
  checkPresetMatrixAndIdempotency();
  checkPreviouslyUnwiredOptions();
  checkNewStyleOptions();
  checkDirectives();
  checkSchemaConfigAndLayeredResolution();
  checkBestEffortMalformedSql();
  checkPhase2SemanticLayoutAndEditorConfig();
  checkDamengPlSqlFormatting();
  checkRoutineMaxEmptyLines();
  checkShortFunctionCallsAndComplexCteWindowFormatting();
  checkCaseInAggregateAndSelectListAlignment();
  checkDamengAssociativeArrayAndBulkCollect();
  checkInsertValuesAndDamengCompatCases();
  checkUnclosedQuoteIsolationAndLiterals();
  checkRecursiveTreeFormatterCases();
  checkBlankLinesBetweenStatementsDefault();
  checkAtAccountAndLinkSpacing();
  checkViewBodyNewLineAndMysqlOffset();
  checkPgRaiseTriggerMatViewAndCreateOrReplace();
  checkSqliteTriggerInsertValuesIndent();
  checkLineCommentWrapAndStandalone();
  checkCstFormatSqlRange();
  checkFmtOffOnDirectives();
  checkTriggerAndUpdateCaseAlignment();
  checkNestedCaseSubqueryAndAnalyticsFormatting();
  checkPrefixColonSpacing();
  std::cout << "formatter_styles_test: all checks passed\n";
  return 0;
}
