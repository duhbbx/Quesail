// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <algorithm>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void check(bool cond, std::string_view name, std::string_view msg) {
  if (!cond) {
    std::cerr << "FAIL [" << name << "]: " << msg << '\n';
    ++gFailures;
  }
}

std::string applyEdits(const std::string &src, std::vector<sc::TextEdit> edits) {
  std::sort(edits.begin(), edits.end(), [](const sc::TextEdit &a, const sc::TextEdit &b) {
    return a.range.begin != b.range.begin ? a.range.begin > b.range.begin : a.range.end > b.range.end;
  });
  std::string out = src;
  for (const auto &e : edits) {
    if (e.range.begin <= e.range.end && e.range.end <= out.size())
      out.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return out;
}

bool containsRange(const std::vector<sc::SymbolOccurrence> &occs, std::size_t pos) {
  for (const auto &o : occs)
    if (o.range.begin <= pos && pos < o.range.end) return true;
  return false;
}

bool hasWriteAt(const std::vector<sc::SymbolOccurrence> &occs, std::size_t pos) {
  for (const auto &o : occs)
    if (o.range.begin <= pos && pos < o.range.end && o.isWrite) return true;
  return false;
}

const char *kDamengPkgScript = R"(
CREATE OR REPLACE PACKAGE DM_DEMO.PKG_ORDER_BIZ AS
    C_VIP_DISCOUNT CONSTANT DECIMAL := 0.10;
    PROCEDURE P_CHANGE_STATUS(
        P_ORDER_ID IN BIGINT,
        P_NEW_STATUS IN VARCHAR
    );
    FUNCTION F_GET_CUSTOMER_TOTAL(P_CUSTOMER_ID IN BIGINT) RETURN DECIMAL;
    FUNCTION F_BATCH_DISCOUNT(P_ORDER_IDS IN VARCHAR) RETURN DECIMAL;
END PKG_ORDER_BIZ;
/
CREATE OR REPLACE PACKAGE BODY DM_DEMO.PKG_ORDER_BIZ AS
    FUNCTION F_IS_VALID_TRANSITION(
        P_OLD_STATUS IN VARCHAR,
        P_NEW_STATUS IN VARCHAR
    ) RETURN BOOLEAN
    IS
    BEGIN
        IF P_OLD_STATUS = 'NEW' AND P_NEW_STATUS IN ('PAID','CANCELLED') THEN
            RETURN TRUE;
        ELSIF P_OLD_STATUS = 'PAID' AND P_NEW_STATUS IN ('SHIPPED','CANCELLED') THEN
            RETURN TRUE;
        ELSIF P_OLD_STATUS = 'SHIPPED' AND P_NEW_STATUS = 'CLOSED' THEN
            RETURN TRUE;
        ELSE
            RETURN FALSE;
        END IF;
    END;

    PROCEDURE P_CHANGE_STATUS(
        P_ORDER_ID IN BIGINT,
        P_NEW_STATUS IN VARCHAR
    )
    IS
        V_OLD_STATUS VARCHAR(16);
    BEGIN
        SELECT STATUS INTO V_OLD_STATUS
        FROM DM_DEMO.T_ORDER
        WHERE ORDER_ID = P_ORDER_ID
        FOR UPDATE;

        IF NOT F_IS_VALID_TRANSITION(V_OLD_STATUS, P_NEW_STATUS) THEN
            RAISE_APPLICATION_ERROR(-20020, '非法状态流转');
        END IF;

        UPDATE DM_DEMO.T_ORDER
        SET STATUS = P_NEW_STATUS
        WHERE ORDER_ID = P_ORDER_ID;

        COMMIT;
    END;

    FUNCTION F_GET_CUSTOMER_TOTAL(P_CUSTOMER_ID IN BIGINT) RETURN DECIMAL
    IS
        V_TOTAL DECIMAL(14,2);
    BEGIN
        SELECT NVL(SUM(TOTAL_AMOUNT), 0) INTO V_TOTAL
        FROM DM_DEMO.T_ORDER
        WHERE CUSTOMER_ID = P_CUSTOMER_ID;
        RETURN V_TOTAL;
    END;

    FUNCTION F_BATCH_DISCOUNT(P_ORDER_IDS IN VARCHAR) RETURN DECIMAL
    IS
        V_TOTAL DECIMAL(14,2) := 0;
        V_AMOUNT DECIMAL(14,2);
        V_ID NUMBER;
    BEGIN
        FOR R IN (
            SELECT REGEXP_SUBSTR(P_ORDER_IDS, '[^,]+', 1, LEVEL) AS ID_STR
            FROM DUAL
            CONNECT BY LEVEL <= REGEXP_COUNT(P_ORDER_IDS, ',') + 1
        ) LOOP
            V_ID := TO_NUMBER(R.ID_STR);
            SELECT NVL(SUM(TOTAL_AMOUNT), 0) INTO V_AMOUNT
            FROM DM_DEMO.T_ORDER
            WHERE ORDER_ID = V_ID;
            V_TOTAL := V_TOTAL + V_AMOUNT;
        END LOOP;
        RETURN ROUND(V_TOTAL * (1 - C_VIP_DISCOUNT), 2);
    END;
END PKG_ORDER_BIZ;
/
)";

} // namespace

int main() {
  // 1. Dameng Package Spec <-> Body occurrences & safe rename
  {
    sc::LanguageOptions opts;
    opts.extension = sc::SqlExtension::Dameng;
    sc::MemoryCatalog catalog;
    catalog.tables.push_back({"", "DM_DEMO", "T_ORDER",
                              {{"ORDER_ID", sc::ValueType::Integer},
                               {"CUSTOMER_ID", sc::ValueType::Integer},
                               {"STATUS", sc::ValueType::String},
                               {"TOTAL_AMOUNT", sc::ValueType::Decimal}},
                              true, true});
    const sc::NameResolutionContext names{"", "DM_DEMO", sc::Dialect::Oracle};
    const std::string script = kDamengPkgScript;

    const std::size_t specConstPos = script.find("C_VIP_DISCOUNT");
    const std::size_t bodyConstPos = script.find("1 - C_VIP_DISCOUNT") + 4;
    const auto occsFromSpec = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, specConstPos + 1);
    const auto occsFromBody = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, bodyConstPos + 1);
    check(occsFromSpec.size() == 2 && containsRange(occsFromSpec, specConstPos) &&
              containsRange(occsFromSpec, bodyConstPos) && hasWriteAt(occsFromSpec, specConstPos),
          "dm-occ-const-from-spec", "expected spec decl (write) + body ref for C_VIP_DISCOUNT, got " +
              std::to_string(occsFromSpec.size()));
    check(occsFromBody.size() == 2 && containsRange(occsFromBody, specConstPos) &&
              containsRange(occsFromBody, bodyConstPos),
          "dm-occ-const-from-body", "expected spec decl + body ref from body cursor, got " +
              std::to_string(occsFromBody.size()));

    // V_TOTAL scoped ONLY to F_BATCH_DISCOUNT (must NOT leak into F_GET_CUSTOMER_TOTAL)
    const std::size_t batchTotalDecl = script.find("V_TOTAL DECIMAL(14,2) := 0");
    const std::size_t getTotalDecl = script.find("V_TOTAL DECIMAL(14,2);");
    const std::size_t batchTotalReturn = script.find("ROUND(V_TOTAL *") + 6;
    const auto batchTotalOccs = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, batchTotalReturn + 1);
    check(containsRange(batchTotalOccs, batchTotalDecl) &&
              containsRange(batchTotalOccs, batchTotalReturn) &&
              !containsRange(batchTotalOccs, getTotalDecl) &&
              batchTotalOccs.size() == 4,
          "dm-occ-local-scope", "expected 4 V_TOTAL occurrences strictly in F_BATCH_DISCOUNT, got " +
              std::to_string(batchTotalOccs.size()));

    // P_NEW_STATUS scoped to P_CHANGE_STATUS (spec + body), NOT F_IS_VALID_TRANSITION
    const std::size_t specParamPos = script.find("P_NEW_STATUS IN VARCHAR");
    const std::size_t privateParamPos = script.find("P_NEW_STATUS IN VARCHAR", specParamPos + 1);
    const std::size_t changeParamDecl = script.find("P_NEW_STATUS IN VARCHAR", privateParamPos + 1);
    const std::size_t changeParamRef = script.find("SET STATUS = P_NEW_STATUS") + 13;
    const auto paramOccs = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, changeParamRef + 1);
    check(containsRange(paramOccs, specParamPos) &&
              containsRange(paramOccs, changeParamDecl) &&
              containsRange(paramOccs, changeParamRef) &&
              !containsRange(paramOccs, privateParamPos),
          "dm-occ-param-scope", "expected spec + P_CHANGE_STATUS param only, got " +
              std::to_string(paramOccs.size()));

    // Private function F_IS_VALID_TRANSITION: decl + call
    const std::size_t fnDecl = script.find("FUNCTION F_IS_VALID_TRANSITION") + 9;
    const std::size_t fnCall = script.find("IF NOT F_IS_VALID_TRANSITION") + 7;
    const auto fnOccs = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, fnCall + 1);
    check(fnOccs.size() == 2 && containsRange(fnOccs, fnDecl) && containsRange(fnOccs, fnCall),
          "dm-occ-private-fn", "expected 2 occurrences for F_IS_VALID_TRANSITION, got " +
              std::to_string(fnOccs.size()));

    // Package name: spec header + spec END + body header + body END
    const std::size_t pkgSpecHead = script.find("DM_DEMO.PKG_ORDER_BIZ") + 8;
    const std::size_t pkgSpecEnd = script.find("END PKG_ORDER_BIZ;") + 4;
    const std::size_t pkgBodyHead = script.find("BODY DM_DEMO.PKG_ORDER_BIZ") + 13;
    const std::size_t pkgBodyEnd = script.rfind("END PKG_ORDER_BIZ;") + 4;
    const auto pkgOccs = sc::collectSymbolOccurrencesInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, pkgSpecHead + 1);
    check(pkgOccs.size() == 4 && containsRange(pkgOccs, pkgSpecHead) &&
              containsRange(pkgOccs, pkgSpecEnd) && containsRange(pkgOccs, pkgBodyHead) &&
              containsRange(pkgOccs, pkgBodyEnd),
          "dm-occ-package-name", "expected 4 package name occurrences, got " +
              std::to_string(pkgOccs.size()));

    // Safe rename: C_VIP_DISCOUNT -> C_MEMBER_DISCOUNT and recompile spec + body
    const auto renameConst = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, bodyConstPos + 1, "C_MEMBER_DISCOUNT");
    check(renameConst.ok && renameConst.edits.size() == 2, "dm-rename-const-ok",
          renameConst.ok ? "expected 2 edits" : renameConst.error);
    if (renameConst.ok) {
      const std::string updated = applyEdits(script, renameConst.edits);
      const auto slash = updated.find("\n/\n");
      const auto specComp = sc::compile(sc::Dialect::Oracle, updated.substr(0, slash), opts, &catalog, names);
      sc::ScriptContext ctx(sc::Dialect::Oracle, &catalog, names);
      for (auto rid : specComp->model.roots) (void)ctx.observe(specComp->model, rid);
      const auto bodyRc = sc::compileRoutine(sc::Dialect::Oracle, updated.substr(slash + 3), opts, &ctx, names);
      check(specComp->ok() && bodyRc.diagnostics.empty(), "dm-rename-const-recompile",
            bodyRc.diagnostics.empty() ? "spec failed" : bodyRc.diagnostics.front().message);
    }

    // Safe rename: local V_TOTAL in F_BATCH_DISCOUNT -> V_GRAND_TOTAL (leaves F_GET_CUSTOMER_TOTAL untouched)
    const auto renameLocal = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, batchTotalReturn + 1, "V_GRAND_TOTAL");
    check(renameLocal.ok && renameLocal.edits.size() == 4, "dm-rename-local-ok",
          renameLocal.ok ? "expected 4 edits" : renameLocal.error);
    if (renameLocal.ok) {
      const std::string updated = applyEdits(script, renameLocal.edits);
      check(updated.find("V_TOTAL DECIMAL(14,2);") != std::string::npos &&
                updated.find("V_GRAND_TOTAL DECIMAL(14,2) := 0") != std::string::npos,
            "dm-rename-local-isolated", "expected F_GET_CUSTOMER_TOTAL V_TOTAL to remain untouched");
    }

    // Safety checks (all must be BLOCKED)
    const std::size_t amountDecl = script.find("V_AMOUNT DECIMAL(14,2);");
    const auto dupErr = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, amountDecl + 1, "V_TOTAL");
    check(!dupErr.ok, "dm-rename-block-dup", "expected same-scope collision to fail");

    const auto shadowErr = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, specConstPos + 1, "V_TOTAL");
    check(!shadowErr.ok, "dm-rename-block-shadow", "expected inner shadowing conflict to fail");

    const std::size_t orderParamPos = script.find("WHERE ORDER_ID = P_ORDER_ID") + 17;
    const auto colErr = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, orderParamPos + 1, "ORDER_ID");
    check(!colErr.ok, "dm-rename-block-sql-col", "expected embedded SQL column collision to fail");

    const std::size_t oldStatusDecl = script.find("V_OLD_STATUS VARCHAR(16);");
    const auto kwErr = sc::computeSqlRenameEditsInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, oldStatusDecl + 1, "SELECT");
    check(!kwErr.ok, "dm-rename-block-keyword", "expected reserved keyword rename to fail");

    // RefactoringEngine SafeRenameSymbol on package constant
    sc::RefactoringRequest req;
    req.kind = sc::RefactoringKind::SafeRenameSymbol;
    req.dialect = sc::Dialect::Oracle;
    req.extension = sc::SqlExtension::Dameng;
    req.source = script;
    req.selection = {bodyConstPos + 1, bodyConstPos + 1};
    req.newName = "C_VIP_RATE";
    const auto rplan = sc::planRefactoring(req, &catalog, nullptr, names);
    check(rplan.safeToApply && !rplan.fileEdits.empty() &&
              rplan.fileEdits.front().previewAfter.find("C_VIP_RATE") != std::string::npos,
          "dm-refactor-safe-rename", "expected RefactoringEngine SafeRenameSymbol to succeed");

    req.newName = "V_TOTAL";
    const auto rblock = sc::planRefactoring(req, &catalog, nullptr, names);
    check(!rblock.safeToApply && !rblock.conflicts.empty(),
          "dm-refactor-safe-rename-block", "expected RefactoringEngine to block shadowing rename");
  }

  // 2. MySQL procedure local variable highlight & safe rename
  {
    const std::string mySql =
        "CREATE PROCEDURE p_cnt(IN p_step INT) BEGIN DECLARE v_cnt INT DEFAULT 0; SET v_cnt = v_cnt + p_step; SELECT v_cnt; END";
    const sc::LanguageOptions opts;
    const sc::NameResolutionContext names{"app", "app", sc::Dialect::MySQL};
    const auto refPos = mySql.find("SET v_cnt") + 4;
    const auto occs = sc::collectSymbolOccurrencesInScript(sc::Dialect::MySQL, mySql, opts, nullptr, names, refPos + 1);
    check(occs.size() == 4 && hasWriteAt(occs, refPos), "mysql-occ-var",
          "expected 4 v_cnt occurrences in MySQL proc, got " + std::to_string(occs.size()));
    const auto plan = sc::computeSqlRenameEditsInScript(sc::Dialect::MySQL, mySql, opts, nullptr, names, refPos + 1, "v_total");
    check(plan.ok && plan.edits.size() == 4, "mysql-rename-var",
          plan.ok ? "expected 4 edits" : plan.error);
    const auto bad = sc::computeSqlRenameEditsInScript(sc::Dialect::MySQL, mySql, opts, nullptr, names, refPos + 1, "p_step");
    check(!bad.ok, "mysql-rename-collision", "expected MySQL collision with p_step to fail");
  }

  // 3. PostgreSQL PL/pgSQL function variable highlight, jump, & safe rename
  {
    const std::string pgSql =
        "CREATE FUNCTION f_calc(p_x INT) RETURNS INT LANGUAGE plpgsql AS $$ DECLARE v_acc INT := 0; BEGIN v_acc := v_acc + p_x; RETURN v_acc; END; $$;";
    const sc::LanguageOptions opts;
    const sc::NameResolutionContext names{"analytics", "public", sc::Dialect::PostgreSQL};
    const auto declPos = pgSql.find("v_acc INT");
    const auto refPos = pgSql.find("RETURN v_acc") + 7;
    const auto info = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, pgSql, opts, nullptr, names, refPos + 1);
    check(info.kind == sc::SqlSymbolKind::Variable && info.canJumpToDefinition, "pg-hover-jump-var",
          "expected PG variable hover & jump");
    const auto occs = sc::collectSymbolOccurrencesInScript(sc::Dialect::PostgreSQL, pgSql, opts, nullptr, names, refPos + 1);
    check(occs.size() == 4 && containsRange(occs, declPos) && containsRange(occs, refPos), "pg-occ-var",
          "expected 4 v_acc occurrences in PG function, got " + std::to_string(occs.size()));
    const auto plan = sc::computeSqlRenameEditsInScript(sc::Dialect::PostgreSQL, pgSql, opts, nullptr, names, refPos + 1, "v_sum");
    check(plan.ok && plan.edits.size() == 4, "pg-rename-var",
          plan.ok ? "expected 4 edits" : plan.error);
    const auto bad = sc::computeSqlRenameEditsInScript(sc::Dialect::PostgreSQL, pgSql, opts, nullptr, names, refPos + 1, "p_x");
    check(!bad.ok, "pg-rename-collision", "expected PG collision with p_x to fail");
  }

  // 4. SQL Server T-SQL @variable highlight, jump, & safe rename (preserving @)
  {
    const std::string msSql =
        "CREATE PROCEDURE dbo.sp_add @p_val INT AS BEGIN DECLARE @v_sum INT = 0; SET @v_sum = @v_sum + @p_val; SELECT @v_sum; END";
    const sc::LanguageOptions opts;
    const sc::NameResolutionContext names{"db", "dbo", sc::Dialect::SQLServer};
    const auto declPos = msSql.find("@v_sum INT");
    const auto refPos = msSql.find("SELECT @v_sum") + 7;
    const auto info = sc::inspectSqlSymbolInScript(sc::Dialect::SQLServer, msSql, opts, nullptr, names, refPos + 2);
    check(info.kind == sc::SqlSymbolKind::Variable && info.canJumpToDefinition, "tsql-hover-jump-var",
          "expected T-SQL @v_sum hover & jump");
    const auto occs = sc::collectSymbolOccurrencesInScript(sc::Dialect::SQLServer, msSql, opts, nullptr, names, refPos + 2);
    check(occs.size() == 4 && containsRange(occs, declPos) && containsRange(occs, refPos), "tsql-occ-var",
          "expected 4 @v_sum occurrences in T-SQL proc, got " + std::to_string(occs.size()));
    const auto plan = sc::computeSqlRenameEditsInScript(sc::Dialect::SQLServer, msSql, opts, nullptr, names, refPos + 2, "v_total");
    check(plan.ok && plan.edits.size() == 4 && plan.edits.front().replacement == "@v_total", "tsql-rename-var",
          plan.ok ? "expected 4 @v_total edits" : plan.error);
    const auto bad = sc::computeSqlRenameEditsInScript(sc::Dialect::SQLServer, msSql, opts, nullptr, names, refPos + 2, "@p_val");
    check(!bad.ok, "tsql-rename-collision", "expected T-SQL collision with @p_val to fail");
  }

  if (gFailures > 0) {
    std::cerr << gFailures << " routine rename/highlight check(s) failed\n";
    return 1;
  }
  std::cout << "routine_rename_highlight_test: all checks passed\n";
  return 0;
}
