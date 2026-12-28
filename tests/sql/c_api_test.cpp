#include "quesail/sql/c_api.h"
#include "quesail/sql/optimizer/lint.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

#define CAPI_CHECK(cond)                                                                       \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "CAPI_CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond     \
                << "\n";                                                                       \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

static std::string takeString(char *ptr) {
  CAPI_CHECK(ptr != nullptr);
  std::string s(ptr);
  quesail_sql_free(ptr);
  return s;
}

int main() {
  CAPI_CHECK(quesail_sql_abi_version() == QUESAIL_SQL_C_ABI_VERSION);

  // 1. parse_cst
  const std::string cstResp = takeString(quesail_sql_parse_cst(
      R"({"dialect":"postgresql","sql":"SELECT id, name FROM users WHERE id = 1;","includeTokens":true})"));
  CAPI_CHECK(cstResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(cstResp.find("\"syntaxValid\":true") != std::string::npos);
  CAPI_CHECK(cstResp.find("\"SelectClause\"") != std::string::npos);

  // 2. lint with YAML custom rule pack + quickFix
  const std::string lintResp = takeString(quesail_sql_lint(
      R"({
        "dialect":"mysql",
        "sql":"SELECT IFNULL(a, 0) FROM orders;",
        "lintConfigYaml":"customRules:\n  - id: team.ban_ifnull\n    kind: banned_function\n    severity: error\n    functions: [IFNULL]\n    message: \"Replace {{match}} with COALESCE\"\n    quickFix:\n      title: \"Use COALESCE\"\n      position: replace\n      replacement: \"COALESCE\"\n"
      })"));
  CAPI_CHECK(lintResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(lintResp.find("team.ban_ifnull") != std::string::npos);
  CAPI_CHECK(lintResp.find("\"blocked\":true") != std::string::npos);
  CAPI_CHECK(lintResp.find("COALESCE") != std::string::npos);

  // 3. format (+ blankLinesBetweenStatements, routineMaxEmptyLines, cursor)
  const std::string fmtResp = takeString(quesail_sql_format(
      R"({"dialect":"postgresql","sql":"select a,b from t where a=1","preset":"Readable"})"));
  CAPI_CHECK(fmtResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(fmtResp.find("SELECT") != std::string::npos);

  const std::string fmtGap = takeString(quesail_sql_format(
      R"({"dialect":"postgresql","sql":"select 1; select 2;","blankLinesBetweenStatements":2,"routineMaxEmptyLines":0,"indentWidth":4,"commaPosition":"Trailing"})"));
  CAPI_CHECK(fmtGap.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(fmtGap.find("\\n\\n\\nSELECT 2;") != std::string::npos);

  const std::string fmtCursor = takeString(quesail_sql_format(
      R"({"dialect":"postgresql","sql":"select 1 from a;select 2 from b;","cursor":20})"));
  CAPI_CHECK(fmtCursor.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(fmtCursor.find("select 1 from a;") != std::string::npos);
  CAPI_CHECK(fmtCursor.find("SELECT 2") != std::string::npos);

  // 3b. Semantic trap lint rules (QSQL050-053) + quickFixes
  const std::string trapResp = takeString(quesail_sql_lint(
      R"({"dialect":"postgresql","sql":"SELECT * FROM a CROSS JOIN b ON a.id = b.id;"})"));
  CAPI_CHECK(trapResp.find("lint.cross_join_with_on") != std::string::npos);
  CAPI_CHECK(trapResp.find("fix.cross_join_to_inner_join") != std::string::npos);

  const std::string fwResp = takeString(quesail_sql_lint(
      "{\"dialect\":\"oracle\",\"sql\":\"select a" "\xEF\xBC\x8C" "b from t" "\xEF\xBC\x9B" "\"}"));
  CAPI_CHECK(fwResp.find("lint.fullwidth_punctuation") != std::string::npos);
  CAPI_CHECK(fwResp.find("fix.replace_fullwidth_punctuation") != std::string::npos);

  const std::string unusedResp = takeString(quesail_sql_lint(
      R"({"dialect":"postgresql","sql":"WITH c AS (SELECT id, unused_col FROM users) SELECT id FROM c"})"));
  CAPI_CHECK(unusedResp.find("lint.unused_cte_or_subquery_column") != std::string::npos);
  CAPI_CHECK(unusedResp.find("\"unnecessary\":true") != std::string::npos);
  CAPI_CHECK(unusedResp.find("\"tags\":[1]") != std::string::npos);

  // 4. complete
  const std::string cmpResp = takeString(quesail_sql_complete(
      R"({"dialect":"postgresql","sql":"SELECT o. FROM orders o","offset":9,"catalog":{"tables":[{"name":"orders","columns":[{"name":"order_id","type":"int"},{"name":"total_amt","type":"decimal"}]}]}})"));
  CAPI_CHECK(cmpResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(cmpResp.find("order_id") != std::string::npos);

  // 5. convert (MySQL -> PostgreSQL)
  const std::string convResp = takeString(quesail_sql_convert(
      R"({"sourceDialect":"mysql","targetDialect":"postgresql","sql":"SELECT `id` FROM `users` LIMIT 10;","mode":"portable"})"));
  CAPI_CHECK(convResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(convResp.find("\\\"id\\\"") != std::string::npos);

  // 6. optimize
  const std::string optResp = takeString(quesail_sql_optimize(
      R"({"dialect":"postgresql","sql":"SELECT id FROM orders WHERE id = 1","catalog":{"tables":[{"name":"orders","rows":50000,"columns":[{"name":"id","type":"int"}]}]}})"));
  CAPI_CHECK(optResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(optResp.find("\"bestPlan\"") != std::string::npos);

  // 7. explain_feedback
  const std::string fbResp = takeString(quesail_sql_explain_feedback(
      R"json({"dialect":"postgresql","sql":"SELECT id FROM orders WHERE id = 1","catalog":{"tables":[{"name":"orders","rows":10000,"columns":[{"name":"id","type":"int"}]}]},"explainText":"Seq Scan on orders  (cost=0.00..250.00 rows=100 width=4) (actual time=0.01..5.10 rows=4200 loops=1)"})json"));
  CAPI_CHECK(fbResp.find("\"ok\":true") != std::string::npos);
  CAPI_CHECK(fbResp.find("\"parsed\":true") != std::string::npos);

  // 8. Generic dispatcher + aliases + invalid op / JSON error handling
  const std::string dispResp = takeString(quesail_sql_invoke(
      "parse/cst", R"({"dialect":"sqlite","sql":"SELECT 1;"})"));
  CAPI_CHECK(dispResp.find("\"ok\":true") != std::string::npos);

  const std::string badOp = takeString(quesail_sql_invoke("nonexistent_op", "{}"));
  CAPI_CHECK(badOp.find("\"ok\":false") != std::string::npos);

  const std::string badJson = takeString(quesail_sql_lint("{not valid json"));
  CAPI_CHECK(badJson.find("\"ok\":false") != std::string::npos);

  // 9. Free nullptr must be safe
  quesail_sql_free(nullptr);

  std::cout << "All quesail_sql_c ABI tests passed.\n";
  return 0;
}
