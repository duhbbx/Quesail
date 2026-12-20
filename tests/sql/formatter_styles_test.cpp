#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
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
    assert(r.ok && r.sql.find("a,\n") != std::string::npos && r.sql.find("1,\n") != std::string::npos);

    FormatStyle rf;
    rf.functionArguments = ListLayout::Vertical;
    const auto rfRes = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "select coalesce(a, b, c) from t;", rf);
    assert(rfRes.ok && rfRes.sql.find("a,\n") != std::string::npos);

    FormatStyle rp;
    rp.routineParameters = ListLayout::Vertical;
    const auto rpRes = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL, "create function f(a int, b text) returns int language sql as $$ select 1 $$;", rp);
    assert(rpRes.ok && rpRes.sql.find("a INT,\n") != std::string::npos);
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
    assert(rb.ok && rb.sql.find("coalesce(\n") != std::string::npos &&
           rb.sql.find("\n)") != std::string::npos);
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
       "SELECT a, b\nFROM t\nLEFT JOIN s ON;\n\nSELECT x\nFROM y\nWHERE a = 1\n  AND"},
      {"select a,b from t where (a=1 and b=2; select c,d from s;",
       "SELECT a, b\nFROM t\nWHERE (a = 1\n  AND b = 2;\n\nSELECT c, d\nFROM s;"},
      {"select a,b from t where a=1) and b=2;",
       "SELECT a, b\nFROM t\nWHERE a = 1)\n  AND b = 2;"},
      {"create table t (id int primary key, name varchar(50), );",
       "CREATE TABLE t (\n  id INT PRIMARY KEY,\n  name VARCHAR(50),\n);"},
      {"select   a,b   from   users   where   name = 'unterminated",
       "SELECT a, b\nFROM users\nWHERE name = 'unterminated"},
      {"select   a,b   from   users   /* unclosed comment",
       "SELECT a, b\nFROM users /* unclosed comment"},
      {"select a,b from ${schema}.orders where id=#{userId} and status=1;",
       "SELECT a, b\nFROM ${schema}.orders\nWHERE id = #{userId}\n  AND status = 1;"},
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
           r.sql.find("\n  PARTITION BY") != std::string::npos &&
           r.sql.find("\n  ORDER BY") != std::string::npos &&
           r.sql.find("\n  ROWS BETWEEN") != std::string::npos);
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
    const auto r = cst::formatSqlCstPreservingTrivia(
        Dialect::PostgreSQL,
        "declare x int := 1; very_long_var varchar(20) := 'hi'; begin select x; end;",
        st);
    assert(r.ok);
    const auto d1 = r.sql.find("INT");
    const auto d2 = r.sql.find("VARCHAR(20)");
    assert(d1 != std::string::npos && d2 != std::string::npos);
    const auto c1 = d1 - (r.sql.rfind('\n', d1) == std::string::npos ? 0 : r.sql.rfind('\n', d1) + 1);
    const auto c2 = d2 - (r.sql.rfind('\n', d2) == std::string::npos ? 0 : r.sql.rfind('\n', d2) + 1);
    assert(c1 == c2);
    assert(cst::formatSqlCstPreservingTrivia(Dialect::PostgreSQL, r.sql, st).sql == r.sql);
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
  assert(dmBody1.find("employees.employee_name%TYPE;\n\nv_emp_sal") != std::string::npos);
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
    if (r1.sql.find("SYS_CONNECT_BY_PATH(department_name, '/')") == std::string::npos ||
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

} // namespace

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
  std::cout << "formatter_styles_test: all checks passed\n";
  return 0;
}
