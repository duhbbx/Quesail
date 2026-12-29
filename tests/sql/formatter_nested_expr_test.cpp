// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/formatter.hpp"
#include <cassert>
#include <iostream>
#include <string>

namespace {

using namespace quesail::sql;
using compiler::CaseThenStyle;
using compiler::CaseWhenIndent;
using compiler::ClauseBodyStyle;
using compiler::Dialect;
using compiler::FormatOptions;
using compiler::FormatStyle;
using compiler::SqlExtension;
using compiler::formatPreset;

std::size_t colAt(const std::string &sql, std::size_t pos) {
  const std::size_t nl = sql.rfind('\n', pos);
  return nl == std::string::npos ? pos : (pos - nl - 1);
}

int countParenBalance(const std::string &sql) {
  int depth = 0;
  bool inSingle = false;
  bool inDouble = false;
  for (std::size_t i = 0; i < sql.size(); ++i) {
    const char c = sql[i];
    if (inSingle) {
      if (c == '\'') {
        if (i + 1 < sql.size() && sql[i + 1] == '\'') ++i;
        else inSingle = false;
      }
      continue;
    }
    if (inDouble) {
      if (c == '"') {
        if (i + 1 < sql.size() && sql[i + 1] == '"') ++i;
        else inDouble = false;
      }
      continue;
    }
    if (c == '\'') inSingle = true;
    else if (c == '"') inDouble = true;
    else if (c == '(') ++depth;
    else if (c == ')') --depth;
    if (depth < 0) return depth;
  }
  return depth;
}

void assertIdempotentAndBalanced(const std::string &label,
                                 Dialect dialect,
                                 const std::string &sql,
                                 const FormatStyle &style,
                                 const FormatOptions &opts = {}) {
  const auto r1 = cst::formatSqlPreferred(dialect, sql, style, opts);
  if (!r1.ok()) {
    std::cerr << label << " failed\n";
    for (const auto &d : r1.diagnostics) {
      std::cerr << "  " << d.message << "\n";
    }
    assert(false);
  }
  if (countParenBalance(r1.sql) != 0) {
    std::cerr << label << " unbalanced parens:\n" << r1.sql << "\n";
    assert(false);
  }
  const auto r2 = cst::formatSqlPreferred(dialect, r1.sql, style, opts);
  if (!r2.ok() || r2.sql != r1.sql) {
    std::cerr << label << " not idempotent:\n--- R1 ---\n"
              << r1.sql << "\n--- R2 ---\n"
              << r2.sql << "\n";
    assert(false);
  }
}

} // namespace

void checkNestedCaseSubqueryAndAnalyticsFormatting() {
  FormatOptions dmOpts;
  dmOpts.language.extension = SqlExtension::Dameng;
  dmOpts.bestEffortOnSyntaxError = true;

  const FormatStyle nav = formatPreset("Navicat");
  FormatStyle navIndented = nav;
  navIndented.clauseBodyStyle = ClauseBodyStyle::NewLineIndented;
  const FormatStyle dg = formatPreset("DataGrip");

  // P0 #1 & #2: CAST((CASE ... COUNT(CASE WHEN ((SELECT ...) IS NULL ...) THEN 1 END) END) AS DECIMAL(38, 12))
  {
    const std::string sql =
        "SELECT CAST((CASE WHEN COUNT(CASE WHEN (1 = 1) THEN 1 END) > 0 THEN "
        "COUNT(CASE WHEN ((1 = 1) AND (\"AUTH_END_DATE\" IS NOT NULL AND ("
        "(SELECT \"P_QUERY_START\" FROM parameters) IS NULL OR TRUNC(\"AUTH_END_DATE\") >= "
        "(SELECT \"P_QUERY_START\" FROM parameters)) AND ("
        "(SELECT \"P_QUERY_END\" FROM parameters) IS NULL OR TRUNC(\"AUTH_END_DATE\") <= "
        "(SELECT \"P_QUERY_END\" FROM parameters)))) THEN 1 END) END) AS DECIMAL(38, 12)) AS \"VALUE\" "
        "FROM source_3 q;";
    for (const auto *name : {"Navicat", "DataGrip"}) {
      const FormatStyle st = formatPreset(name);
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, sql, st, dmOpts);
      assertIdempotentAndBalanced(std::string("P0#1/#2 ") + name, Dialect::Oracle, sql, st, dmOpts);
      if (r.sql.find("FROM parameters)") != std::string::npos) {
        std::cerr << "Subquery close paren glued to FROM parameters [" << name << "]:\n"
                  << r.sql << "\n";
        assert(false);
      }
      if (r.sql.find("END\n    ) AS DECIMAL") != std::string::npos ||
          r.sql.find("END\n        ) AS DECIMAL") != std::string::npos ||
          r.sql.find("END) AS DECIMAL") == std::string::npos &&
              r.sql.find("END) AS decimal") == std::string::npos) {
        std::cerr << "P0#1 orphan close paren around CAST((CASE ...) AS DECIMAL) [" << name << "]:\n"
                  << r.sql << "\n";
        assert(false);
      }
      if (r.sql.find("END\n            )") != std::string::npos ||
          r.sql.find("END\n                )") != std::string::npos) {
        std::cerr << "P0#2 orphan close paren after COUNT(CASE ... END) [" << name << "]:\n"
                  << r.sql << "\n";
        assert(false);
      }
      const std::size_t outerCasePos = r.sql.find("CASE");
      const std::size_t outerWhenPos = r.sql.find("WHEN");
      const std::size_t thenPos = r.sql.find("THEN");
      assert(outerCasePos != std::string::npos && outerWhenPos != std::string::npos && thenPos != std::string::npos);
      assert(colAt(r.sql, outerWhenPos) == colAt(r.sql, outerCasePos) + st.indentWidth);
    }
  }

  // Screenshot regression: QUAL_COVER_RATE nested COUNT(CASE ...) inside WHEN/THEN/NULLIF
  {
    const std::string qcrSql =
        "SELECT 'QUAL_COVER_RATE' AS \"CODE\", 'summary' AS \"DIMENSION\", '' AS \"LABEL\", "
        "CAST((CASE WHEN (COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL "
        "AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined', '无') "
        "AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0) THEN 1 END)) > 0 "
        "THEN (COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL "
        "AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined', '无') "
        "AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0 AND \"_CAN_MIN\" = 1) THEN 1 END)) * 100.0 / "
        "NULLIF((COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL "
        "AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined', '无') "
        "AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0) THEN 1 END)), 0) "
        "END) AS DECIMAL(38, 12)) AS \"VALUE\", '%' AS \"UNIT\" FROM source_1 q;";
    for (const auto *name : {"Navicat", "DataGrip"}) {
      const FormatStyle st = formatPreset(name);
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, qcrSql, st, dmOpts);
      assertIdempotentAndBalanced(std::string("QUAL_COVER_RATE ") + name, Dialect::Oracle, qcrSql, st, dmOpts);
      const std::size_t outerCase = r.sql.find("CASE");
      const std::size_t outerWhen = r.sql.find("WHEN (COUNT(CASE", outerCase != std::string::npos ? outerCase : 0);
      const std::size_t firstCase = outerWhen != std::string::npos ? r.sql.find("CASE", outerWhen) : std::string::npos;
      const std::size_t innerWhen1 = r.sql.find("WHEN (TRIM", firstCase != std::string::npos ? firstCase : 0);
      const std::size_t innerAnd1 = r.sql.find("AND LOWER", innerWhen1 != std::string::npos ? innerWhen1 : 0);
      const std::size_t innerEnd1 = r.sql.find("END)) > 0", innerAnd1 != std::string::npos ? innerAnd1 : 0);
      const std::size_t outerThen = r.sql.find("THEN (COUNT(CASE", innerEnd1 != std::string::npos ? innerEnd1 : 0);
      const std::size_t secondCase = outerThen != std::string::npos ? r.sql.find("CASE", outerThen) : std::string::npos;
      const std::size_t innerEnd2 = r.sql.find("END)) * 100.0", secondCase != std::string::npos ? secondCase : 0);
      const std::size_t nullifPos = r.sql.find("NULLIF(", innerEnd2 != std::string::npos ? innerEnd2 : 0);
      const std::size_t thirdCase = nullifPos != std::string::npos ? r.sql.find("CASE", nullifPos) : std::string::npos;
      const std::size_t innerWhen3 = r.sql.find("WHEN (TRIM", thirdCase != std::string::npos ? thirdCase : 0);
      const std::size_t innerAnd3 = r.sql.find("AND LOWER", innerWhen3 != std::string::npos ? innerWhen3 : 0);
      const std::size_t innerEnd3 = r.sql.find("END)),", innerAnd3 != std::string::npos ? innerAnd3 : 0);
      const std::size_t outerEnd = r.sql.find("END) AS", innerEnd3 != std::string::npos ? innerEnd3 : 0);
      if (outerCase == std::string::npos || outerWhen == std::string::npos ||
          firstCase == std::string::npos || innerWhen1 == std::string::npos ||
          innerAnd1 == std::string::npos || innerEnd1 == std::string::npos ||
          outerThen == std::string::npos || secondCase == std::string::npos ||
          innerEnd2 == std::string::npos || thirdCase == std::string::npos ||
          innerWhen3 == std::string::npos || innerAnd3 == std::string::npos ||
          innerEnd3 == std::string::npos || outerEnd == std::string::npos) {
        std::cerr << "QUAL_COVER_RATE structure mismatch [" << name << "]:\n" << r.sql << "\n";
        assert(false);
      }
      const std::size_t iw = st.indentWidth;
      if (colAt(r.sql, outerWhen) != colAt(r.sql, outerCase) + iw ||
          colAt(r.sql, innerWhen1) != colAt(r.sql, firstCase) + iw ||
          colAt(r.sql, innerAnd1) != colAt(r.sql, innerWhen1) + iw ||
          colAt(r.sql, innerEnd1) != colAt(r.sql, firstCase) ||
          colAt(r.sql, outerThen) != colAt(r.sql, outerWhen) ||
          colAt(r.sql, innerEnd2) != colAt(r.sql, secondCase) ||
          colAt(r.sql, innerWhen3) != colAt(r.sql, thirdCase) + iw ||
          colAt(r.sql, innerAnd3) != colAt(r.sql, innerWhen3) + iw ||
          colAt(r.sql, innerEnd3) != colAt(r.sql, thirdCase) ||
          colAt(r.sql, outerEnd) != colAt(r.sql, outerCase)) {
        std::cerr << "QUAL_COVER_RATE column mismatch [" << name << "]:\n" << r.sql << "\n";
        assert(false);
      }
    }
    FormatStyle navInd = nav;
    navInd.clauseBodyStyle = ClauseBodyStyle::NewLineIndented;
    assertIdempotentAndBalanced("QUAL_COVER_RATE NewLineIndented", Dialect::Oracle, qcrSql, navInd, dmOpts);
  }

  // P0 #3: MIN((...)) OVER (...) <> MAX((...)) OVER (...) inside WHEN must not leave orphan ')' at WHEN column.
  {
    const std::string sql =
        "SELECT CASE WHEN MIN((CAST(LENGTH(COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) "
        "|| ':' || COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '') "
        "|| CAST(LENGTH(COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) "
        "|| ':' || COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), ''))) OVER (PARTITION BY \"_DEDUP_KEY\") "
        "<> MAX((CAST(LENGTH(COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) "
        "|| ':' || COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '') "
        "|| CAST(LENGTH(COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) "
        "|| ':' || COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), ''))) OVER (PARTITION BY \"_DEDUP_KEY\") "
        "OR (1 = 0) THEN 1 ELSE 0 END AS \"_CONFLICT\" FROM t;";
    const auto r = cst::formatSqlPreferred(Dialect::Oracle, sql, nav, dmOpts);
    assertIdempotentAndBalanced("P0#3 MIN/MAX in WHEN", Dialect::Oracle, sql, nav, dmOpts);
    const std::size_t whenPos = r.sql.find("WHEN ");
    const std::size_t minPos = r.sql.find("MIN(");
    assert(whenPos != std::string::npos && minPos != std::string::npos);
    if (r.sql.find("MIN(\n") != std::string::npos || r.sql.find("MAX(\n") != std::string::npos) {
      std::cerr << "P0#3 single-arg MIN/MAX should not wrap outer paren in Fit mode:\n" << r.sql << "\n";
      assert(false);
    }
    // Check P2 #7: over-limit concat chain wraps onto multiple lines.
    if (r.sql.find("||") == std::string::npos || r.sql.find("\n") == std::string::npos) {
      std::cerr << "P2#7 expected wrapped concat chain:\n" << r.sql << "\n";
      assert(false);
    }
  }

  // P0 #4: COUNT(DISTINCT CASE ... END) aligns WHEN/END to CASE's column position.
  {
    const std::string sql =
        "SELECT COUNT(DISTINCT CASE WHEN TRIM(CAST(\"BASIS_STANDARD_NO\" AS VARCHAR(2000))) IS NOT NULL "
        "THEN REPLACE(TRIM(\"BASIS_STANDARD_NO\"), ' ', '') END) AS \"VAL\" FROM source_2 q;";
    const auto r = cst::formatSqlPreferred(Dialect::Oracle, sql, nav, dmOpts);
    assertIdempotentAndBalanced("P0#4 COUNT(DISTINCT CASE)", Dialect::Oracle, sql, nav, dmOpts);
    const std::size_t casePos = r.sql.find("CASE");
    const std::size_t whenPos = r.sql.find("WHEN ");
    const std::size_t endPos = r.sql.find("END) AS");
    assert(casePos != std::string::npos && whenPos != std::string::npos && endPos != std::string::npos);
    if (colAt(r.sql, whenPos) != colAt(r.sql, casePos) + nav.indentWidth ||
        colAt(r.sql, endPos) != colAt(r.sql, casePos)) {
      std::cerr << "P0#4 COUNT(DISTINCT CASE) misaligned (case=" << colAt(r.sql, casePos)
                << ", when=" << colAt(r.sql, whenPos)
                << ", end=" << colAt(r.sql, endPos) << "):\n" << r.sql << "\n";
      assert(false);
    }
  }

  // P0 #5: FROM (SELECT ...) q derived-table parens align under both SameLine and NewLineIndented.
  {
    const std::string sql =
        "SELECT \"_GROUP\" AS \"LABEL\" FROM (SELECT z.*, CAST(\"COMPANY_NAME\" AS VARCHAR(2000)) AS \"_GROUP\" "
        "FROM source_0 z) q GROUP BY \"_GROUP\";";
    for (const bool indented : {false, true}) {
      FormatStyle st = indented ? navIndented : nav;
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, sql, st, dmOpts);
      assertIdempotentAndBalanced(indented ? "P0#5 NewLineIndented" : "P0#5 SameLine",
                                  Dialect::Oracle, sql, st, dmOpts);
      const std::size_t openSub = r.sql.find("(\n");
      const std::size_t closeSub = r.sql.find(") q");
      const std::size_t innerSel = r.sql.find("SELECT\n", openSub != std::string::npos ? openSub : 0);
      assert(openSub != std::string::npos && closeSub != std::string::npos);
      if (colAt(r.sql, closeSub) != colAt(r.sql, openSub)) {
        std::cerr << "P0#5 derived table paren mismatch:\n" << r.sql << "\n";
        assert(false);
      }
      if (indented) {
        assert(innerSel != std::string::npos && colAt(r.sql, innerSel) == colAt(r.sql, openSub) + st.indentWidth);
      }
    }
  }

  // P1 #6: CTE / subquery WHERE ... AND ... breaks cleanly inside CTEs.
  {
    const std::string sql =
        "WITH s0 AS (SELECT * FROM \"T_FULL\" WHERE 1 = 1 AND \"COMPANY_NAME\" IN (?, ?, ?) "
        "AND \"DATA_CUTOFF_DATE\" < ? AND \"DATA_CUTOFF_DATE\" IS NOT NULL) SELECT * FROM s0;";
    const auto r = cst::formatSqlPreferred(Dialect::Oracle, sql, nav, dmOpts);
    assertIdempotentAndBalanced("P1#6 CTE WHERE AND", Dialect::Oracle, sql, nav, dmOpts);
    if (r.sql.find("\n") == std::string::npos ||
        r.sql.find("AND \"COMPANY_NAME\"") == std::string::npos ||
        r.sql.find("WHERE 1 = 1 AND \"COMPANY_NAME\"") != std::string::npos) {
      std::cerr << "P1#6 expected WHERE AND break inside CTE:\n" << r.sql << "\n";
      assert(false);
    }
  }

  // Full end-to-end analytics query (multi-CTE + UNION ALL + nested CASE + scalar subqueries).
  {
    const std::string fullSql =
        "WITH parameters AS ("
        "SELECT CAST(? AS DATE) AS \"P_QUERY_START\", CAST(? AS DATE) AS \"P_QUERY_END\", "
        "CAST(? AS DATE) AS \"P_CUTOFF\", CAST(? AS INT) AS \"P_YEAR\", CAST(? AS INT) AS \"P_TOP_N\" FROM DUAL"
        "), source_0 AS ("
        "SELECT * FROM (SELECT z.*, 0 AS \"_CONFLICT\" FROM (SELECT * FROM \"T_FULL_PROJECT_LIBRARY\" "
        "WHERE 1 = 1 AND \"COMPANY_NAME\" IN (?, ?, ?, ?, ?, ?, ?, ?)) z) f WHERE 1 = 1"
        "), source_1 AS ("
        "SELECT \"COMPANY_NAME\", \"PROJECT_NO\", MAX(\"DATA_CUTOFF_DATE\") AS \"DATA_CUTOFF_DATE\", "
        "MIN(CASE WHEN COALESCE(UPPER(TRIM(CAST(\"CAN_TEST_FLAG\" AS VARCHAR(64)))), '~MISSING~') IN ('Y', '1') THEN 1 ELSE 0 END) AS \"_CAN_MIN\", "
        "MAX(CASE WHEN COALESCE(UPPER(TRIM(CAST(\"CAN_TEST_FLAG\" AS VARCHAR(64)))), '~MISSING~') IN ('Y', '1') THEN 1 ELSE 0 END) AS \"_CAN_MAX\", "
        "COUNT(*) AS \"_SOURCE_ROWS\", 0 AS \"_CONFLICT\" FROM ("
        "SELECT z.*, MAX(TRUNC(\"DATA_CUTOFF_DATE\")) OVER (PARTITION BY \"COMPANY_NAME\") AS \"_LATEST_DATE\" "
        "FROM \"T_FULL_PROJECT_LIBRARY\" z WHERE 1 = 1 AND \"COMPANY_NAME\" IN (?, ?, ?) AND \"DATA_CUTOFF_DATE\" < ? AND \"DATA_CUTOFF_DATE\" IS NOT NULL"
        ") w WHERE TRUNC(\"DATA_CUTOFF_DATE\") = \"_LATEST_DATE\" OR (TRUNC(\"DATA_CUTOFF_DATE\") IS NULL AND \"_LATEST_DATE\" IS NULL) "
        "GROUP BY \"COMPANY_NAME\", \"PROJECT_NO\""
        "), source_3 AS ("
        "SELECT z.*, ROW_NUMBER() OVER (PARTITION BY \"_DEDUP_KEY\" ORDER BY \"ID\" DESC) AS \"_DEDUP_RN\", "
        "CASE WHEN MIN((CAST(LENGTH(COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) || ':' || COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '') || CAST(LENGTH(COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) || ':' || COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), ''))) OVER (PARTITION BY \"_DEDUP_KEY\") <> "
        "MAX((CAST(LENGTH(COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) || ':' || COALESCE(CAST(\"AUTH_START_DATE\" AS VARCHAR(2000)), '') || CAST(LENGTH(COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), '')) AS VARCHAR(10)) || ':' || COALESCE(CAST(\"AUTH_END_DATE\" AS VARCHAR(2000)), ''))) OVER (PARTITION BY \"_DEDUP_KEY\") OR (1 = 0) THEN 1 ELSE 0 END AS \"_CONFLICT\" "
        "FROM \"T_PERSONNEL_AUTHORIZATION\" z WHERE 1 = 1 AND \"AUTH_START_DATE\" IS NOT NULL AND \"AUTH_END_DATE\" >= ? AND \"AUTH_START_DATE\" < ?"
        ") "
        "SELECT 'QUAL_COVER_RATE' AS \"CODE\", 'summary' AS \"DIMENSION\", '' AS \"LABEL\", "
        "CAST((CASE WHEN (COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined') AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0) THEN 1 END)) > 0 "
        "THEN (COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined') AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0 AND \"_CAN_MIN\" = 1) THEN 1 END)) * 100.0 / "
        "NULLIF((COUNT(CASE WHEN (TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000))) IS NOT NULL AND LOWER(TRIM(CAST(\"PROJECT_NO\" AS VARCHAR(2000)))) NOT IN ('-', '/', '#n/a', 'null', 'undefined') AND \"PROJECT_NO\" <> '0' AND \"_CAN_MIN\" = \"_CAN_MAX\" AND \"_CAN_MIN\" >= 0) THEN 1 END)), 0) END) AS DECIMAL(38, 12)) AS \"VALUE\" "
        "FROM source_1 q "
        "UNION ALL "
        "SELECT 'STD_REFERENCE_COUNT' AS \"CODE\", 'companyName' AS \"DIMENSION\", \"_GROUP\" AS \"LABEL\", "
        "CAST((NULLIF(COUNT(DISTINCT CASE WHEN TRIM(CAST(\"BASIS_STANDARD_NO\" AS VARCHAR(2000))) IS NOT NULL THEN REPLACE(REPLACE(TRIM(\"BASIS_STANDARD_NO\"), ' ', ''), CHR(9), '') END), 0)) AS DECIMAL(38, 12)) AS \"VALUE\" "
        "FROM (SELECT z.*, CAST(\"COMPANY_NAME\" AS VARCHAR(2000)) AS \"_GROUP\" FROM source_0 z) q GROUP BY \"_GROUP\" "
        "UNION ALL "
        "SELECT 'QUAL_PERSON_AUTH_EXPIRE_COUNT' AS \"CODE\", 'summary' AS \"DIMENSION\", '' AS \"LABEL\", "
        "CAST((CASE WHEN COUNT(CASE WHEN (1 = 1) THEN 1 END) > 0 THEN COUNT(CASE WHEN ((1 = 1) AND (\"AUTH_END_DATE\" IS NOT NULL AND ((SELECT \"P_QUERY_START\" FROM parameters) IS NULL OR TRUNC(\"AUTH_END_DATE\") >= (SELECT \"P_QUERY_START\" FROM parameters)) AND ((SELECT \"P_QUERY_END\" FROM parameters) IS NULL OR TRUNC(\"AUTH_END_DATE\") <= (SELECT \"P_QUERY_END\" FROM parameters)))) THEN 1 END) END) AS DECIMAL(38, 12)) AS \"VALUE\" "
        "FROM source_3 q;";
    assertIdempotentAndBalanced("Full analytics Navicat", Dialect::Oracle, fullSql, nav, dmOpts);
    assertIdempotentAndBalanced("Full analytics Navicat+NewLineIndented", Dialect::Oracle, fullSql, navIndented, dmOpts);
    assertIdempotentAndBalanced("Full analytics DataGrip", Dialect::Oracle, fullSql, dg, dmOpts);
  }

  // CaseWhenIndent & CaseThenStyle configuration round-trip, schema registration, Tier 1 & Tier 2
  {
    const auto &schema = compiler::formatStyleSchema();
    bool hasWhenOpt = false, hasThenOpt = false;
    for (const auto &d : schema) {
      if (d.key == "CaseWhenIndent") hasWhenOpt = (d.enumValues.size() == 2);
      if (d.key == "CaseThenStyle") hasThenOpt = (d.enumValues.size() == 4);
    }
    assert(hasWhenOpt && hasThenOpt);

    for (const auto thenStyle : {CaseThenStyle::Auto, CaseThenStyle::SameLine,
                                  CaseThenStyle::NewLine, CaseThenStyle::NewLineIndented}) {
      FormatStyle cfg = nav;
      cfg.caseWhenIndent = CaseWhenIndent::SameColumn;
      cfg.caseThenStyle = thenStyle;
      const auto p1 = compiler::parseFormatStyle(compiler::dumpFormatStyle(cfg));
      const auto p2 = compiler::parseFormatStyleConfig(compiler::dumpFormatStyleJson(cfg), {}, true).style;
      assert(p1.caseWhenIndent == CaseWhenIndent::SameColumn && p1.caseThenStyle == thenStyle);
      assert(p2.caseWhenIndent == CaseWhenIndent::SameColumn && p2.caseThenStyle == thenStyle);
    }

    // Tier 1: SELECT CAST((CASE ... END) AS DECIMAL(38, 12))
    const std::string t1Sql =
        "SELECT CAST((CASE WHEN a = 1 THEN 10 ELSE 20 END) AS DECIMAL(38, 12)) AS v FROM t;";
    {
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::SameColumn;
      st.caseThenStyle = CaseThenStyle::SameLine;
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, t1Sql, st, dmOpts);
      assertIdempotentAndBalanced("Tier1 SameColumn+SameLine", Dialect::Oracle, t1Sql, st, dmOpts);
      const std::size_t c = r.sql.find("CASE"), w = r.sql.find("WHEN "), e = r.sql.find("ELSE "), n = r.sql.find("END)");
      assert(c != std::string::npos && w != std::string::npos && e != std::string::npos && n != std::string::npos);
      assert(colAt(r.sql, w) == colAt(r.sql, c) && colAt(r.sql, e) == colAt(r.sql, c) && colAt(r.sql, n) == colAt(r.sql, c));
      assert(r.sql.find("WHEN a = 1 THEN 10") != std::string::npos);
    }
    {
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::SameColumn;
      st.caseThenStyle = CaseThenStyle::NewLine;
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, t1Sql, st, dmOpts);
      assertIdempotentAndBalanced("Tier1 SameColumn+NewLine", Dialect::Oracle, t1Sql, st, dmOpts);
      const std::size_t c = r.sql.find("CASE"), w = r.sql.find("WHEN "), t = r.sql.find("THEN "), n = r.sql.find("END)");
      assert(colAt(r.sql, w) == colAt(r.sql, c) && colAt(r.sql, t) == colAt(r.sql, w) && colAt(r.sql, n) == colAt(r.sql, c));
    }
    {
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::Indented;
      st.caseThenStyle = CaseThenStyle::NewLineIndented;
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, t1Sql, st, dmOpts);
      assertIdempotentAndBalanced("Tier1 Indented+NewLineIndented", Dialect::Oracle, t1Sql, st, dmOpts);
      const std::size_t c = r.sql.find("CASE"), w = r.sql.find("WHEN "), t = r.sql.find("THEN "), n = r.sql.find("END)");
      assert(colAt(r.sql, w) == colAt(r.sql, c) + st.indentWidth &&
             colAt(r.sql, t) == colAt(r.sql, w) + st.indentWidth &&
             colAt(r.sql, n) == colAt(r.sql, c));
    }
    {
      const std::string nestedCondSql =
          "SELECT CASE WHEN (COUNT(CASE WHEN (1 = 1) THEN 1 END)) > 0 THEN (COUNT(CASE WHEN (2 = 2) THEN 1 END)) END AS v FROM t;";
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::Indented;
      st.caseThenStyle = CaseThenStyle::SameLine;
      const auto r = cst::formatSqlPreferred(Dialect::Oracle, nestedCondSql, st, dmOpts);
      assertIdempotentAndBalanced("Tier1 nested SameLine", Dialect::Oracle, nestedCondSql, st, dmOpts);
      assert(r.sql.find("END)) > 0 THEN (COUNT(CASE") != std::string::npos);
    }

    // Tier 2: UPDATE ... SET somecol = CASE WHEN ... THEN ... ELSE ... END;
    const std::string t2Sql = "UPDATE test SET somecol = CASE WHEN 1 = 1 THEN 42 ELSE 0 END;";
    {
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::SameColumn;
      st.caseThenStyle = CaseThenStyle::NewLine;
      const auto r = cst::formatSqlPreferred(Dialect::MySQL, t2Sql, st);
      assertIdempotentAndBalanced("Tier2 SameColumn+NewLine", Dialect::MySQL, t2Sql, st);
      const std::size_t c = r.sql.find("CASE"), w = r.sql.find("WHEN "), t = r.sql.find("THEN "), e = r.sql.find("ELSE "), n = r.sql.find("END;");
      assert(colAt(r.sql, w) == colAt(r.sql, c) && colAt(r.sql, t) == colAt(r.sql, w) &&
             colAt(r.sql, e) == colAt(r.sql, c) && colAt(r.sql, n) == colAt(r.sql, c));
    }
    {
      FormatStyle st = nav;
      st.caseWhenIndent = CaseWhenIndent::Indented;
      st.caseThenStyle = CaseThenStyle::NewLineIndented;
      const auto r = cst::formatSqlPreferred(Dialect::MySQL, t2Sql, st);
      assertIdempotentAndBalanced("Tier2 Indented+NewLineIndented", Dialect::MySQL, t2Sql, st);
      const std::size_t c = r.sql.find("CASE"), w = r.sql.find("WHEN "), t = r.sql.find("THEN "), n = r.sql.find("END;");
      assert(colAt(r.sql, w) == colAt(r.sql, c) + st.indentWidth &&
             colAt(r.sql, t) == colAt(r.sql, w) + st.indentWidth &&
             colAt(r.sql, n) == colAt(r.sql, c));
    }
  }
}
