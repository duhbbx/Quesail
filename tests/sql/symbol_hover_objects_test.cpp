// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void check(bool cond, std::string_view name, std::string_view msg) {
  if (!cond) {
    std::cerr << "FAIL [" << name << "]: " << msg << '\n';
    ++gFailures;
  }
}

std::size_t findOffset(const std::string &src, std::string_view needle, std::size_t from = 0) {
  const auto pos = src.find(needle, from);
  if (pos == std::string::npos) {
    std::cerr << "FAIL: needle not found: " << needle << '\n';
    ++gFailures;
    return 0;
  }
  return pos + 1;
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
            RAISE_APPLICATION_ERROR(-20020, '非法状态流转: ' || V_OLD_STATUS || ' -> ' || P_NEW_STATUS);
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
  // 1. Dameng package spec -> body semantic compilation (BOOLEAN return + C_VIP_DISCOUNT constant)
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
    sc::ScriptContext ctx(sc::Dialect::Oracle, &catalog, names);

    const std::string script = kDamengPkgScript;
    const auto slash = script.find("\n/\n");
    const std::string specSql = script.substr(0, slash);
    const std::string bodySql = script.substr(slash + 3);
    const auto specComp = sc::compile(sc::Dialect::Oracle, specSql, opts, &catalog, names);
    check(specComp->ok(), "dm-pkg-spec-compile",
          specComp->diagnostics.empty() ? "not ok" : specComp->diagnostics.front().message);
    for (auto rootId : specComp->model.roots) {
      const auto err = ctx.observe(specComp->model, rootId);
      check(!err.has_value(), "dm-pkg-spec-observe", err ? err->message : "");
    }
    const auto bodyRc = sc::compileRoutine(sc::Dialect::Oracle, bodySql, opts, &ctx, names);
    if (!bodyRc.diagnostics.empty()) {
      for (const auto &d : bodyRc.diagnostics)
        std::cerr << "  diag: " << d.message << '\n';
    }
    check(bodyRc.diagnostics.empty(), "dm-pkg-body-compile",
          bodyRc.diagnostics.empty() ? "" : bodyRc.diagnostics.front().message);

    // 2. Symbol inspection & jump-to-definition inside package script
    const std::size_t specConstPos = script.find("C_VIP_DISCOUNT");
    const std::size_t bodyConstRef = findOffset(script, "1 - C_VIP_DISCOUNT");
    const auto constInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, bodyConstRef + 3);
    check(constInfo.kind == sc::SqlSymbolKind::Constant, "dm-hover-constant-kind",
          "expected Constant for C_VIP_DISCOUNT");
    check(constInfo.canJumpToDefinition && constInfo.definitionRange.begin == specConstPos,
          "dm-hover-constant-jump", "expected jump to package spec C_VIP_DISCOUNT");

    const std::size_t fnDeclPos = script.find("FUNCTION F_IS_VALID_TRANSITION") + 9;
    const std::size_t fnCallPos = script.find("IF NOT F_IS_VALID_TRANSITION") + 8;
    const auto fnInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, fnCallPos);
    check(fnInfo.kind == sc::SqlSymbolKind::Function, "dm-hover-private-fn-kind",
          "expected Function for F_IS_VALID_TRANSITION");
    check(fnInfo.canJumpToDefinition && fnInfo.definitionRange.begin == fnDeclPos,
          "dm-hover-private-fn-jump", "expected jump to private function decl");
    check(fnInfo.detail.find("BOOLEAN") != std::string::npos, "dm-hover-private-fn-sig",
          "expected BOOLEAN return in signature, got: " + fnInfo.detail);

    const std::size_t varRefPos = script.find("IF NOT F_IS_VALID_TRANSITION(V_OLD_STATUS") + 30;
    const auto varInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, varRefPos);
    check(varInfo.kind == sc::SqlSymbolKind::Variable, "dm-hover-var-kind",
          "expected Variable for V_OLD_STATUS");
    check(varInfo.canJumpToDefinition, "dm-hover-var-jump",
          "expected jump to V_OLD_STATUS declaration");

    const std::size_t paramRefPos = script.find("WHERE ORDER_ID = P_ORDER_ID") + 18;
    const auto paramInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, paramRefPos);
    check(paramInfo.kind == sc::SqlSymbolKind::Parameter, "dm-hover-param-kind",
          "expected Parameter for P_ORDER_ID");
    check(paramInfo.canJumpToDefinition, "dm-hover-param-jump",
          "expected jump to P_ORDER_ID declaration");

    const std::size_t pkgBodyNamePos = script.find("PACKAGE BODY DM_DEMO.PKG_ORDER_BIZ") + 22;
    const auto pkgInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, pkgBodyNamePos);
    check(pkgInfo.kind == sc::SqlSymbolKind::Package, "dm-hover-pkg-kind",
          "expected Package for PKG_ORDER_BIZ");
    check(pkgInfo.canJumpToDefinition, "dm-hover-pkg-jump",
          "expected jump from package body name to spec");

    const std::size_t schemaPos = script.find("FROM DM_DEMO.T_ORDER") + 6;
    const auto schemaInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, schemaPos);
    check(schemaInfo.kind == sc::SqlSymbolKind::Schema, "dm-hover-schema-kind",
          "expected Schema for DM_DEMO");
    check(schemaInfo.detail.find("1 tables") != std::string::npos, "dm-hover-schema-count",
          "expected schema table summary, got: " + schemaInfo.detail);

    const std::size_t tablePos = script.find("FROM DM_DEMO.T_ORDER") + 14;
    const auto tableInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, tablePos);
    check(tableInfo.kind == sc::SqlSymbolKind::Table, "dm-hover-table-kind",
          "expected Table for T_ORDER");

    const std::size_t colPos = script.find("WHERE ORDER_ID = P_ORDER_ID") + 7;
    const auto colInfo = sc::inspectSqlSymbolInScript(
        sc::Dialect::Oracle, script, opts, &catalog, names, colPos);
    check(colInfo.kind == sc::SqlSymbolKind::Column, "dm-hover-col-kind",
          "expected Column for ORDER_ID");
  }

  // 3. Multi-object recognition (database, schema, trigger, procedure, function)
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"analytics", "public", "orders",
                          {{"id", sc::ValueType::Integer}, {"amount", sc::ValueType::Decimal}}, true, true});
    sc::RoutineDefinition proc{"analytics", "public", "sp_recalc", 1, 1, true, false};
    proc.kind = sc::RoutineKind::Procedure;
    proc.comment = "Recalculate order totals";
    cat.routines.push_back(proc);
    sc::RoutineDefinition fn{"analytics", "public", "fn_tax", 1, 1, false, false};
    fn.kind = sc::RoutineKind::Scalar;
    fn.resultType = sc::ValueType::Decimal;
    fn.comment = "Compute tax";
    cat.routines.push_back(fn);
    sc::CatalogObjectDefinition trig;
    trig.kind = sc::CatalogObjectKind::Trigger;
    trig.database = "analytics";
    trig.schema = "public";
    trig.name = "trg_audit";
    trig.parent = "orders";
    trig.comment = "Audit order changes";
    cat.objects.push_back(trig);

    const sc::LanguageOptions pgOpts;
    const sc::NameResolutionContext pgNames{"analytics", "public", sc::Dialect::PostgreSQL};
    const std::string q = "SELECT fn_tax(amount) FROM analytics.public.orders";
    const auto fnRes = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, q, pgOpts, &cat, pgNames, 8);
    check(fnRes.kind == sc::SqlSymbolKind::Function && fnRes.documentation == "Compute tax",
          "pg-hover-fn", "expected Function hover with comment");
    const auto dbRes = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, q, pgOpts, &cat, pgNames, q.find("analytics") + 1);
    check(dbRes.kind == sc::SqlSymbolKind::Database, "pg-hover-db", "expected Database hover");
    const auto scRes = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, q, pgOpts, &cat, pgNames, q.find("public") + 1);
    check(scRes.kind == sc::SqlSymbolKind::Schema, "pg-hover-schema", "expected Schema hover");
    const std::string callSql = "CALL sp_recalc(1)";
    const auto procRes = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, callSql, pgOpts, &cat, pgNames, 6);
    check(procRes.kind == sc::SqlSymbolKind::Procedure && procRes.documentation == "Recalculate order totals",
          "pg-hover-proc", "expected Procedure hover with comment");
    const std::string trigSql = "DROP TRIGGER trg_audit ON orders";
    const auto trigRes = sc::inspectSqlSymbolInScript(sc::Dialect::PostgreSQL, trigSql, pgOpts, &cat, pgNames, 14);
    check(trigRes.kind == sc::SqlSymbolKind::Trigger && trigRes.detail.find("orders") != std::string::npos,
          "pg-hover-trigger", "expected Trigger hover with target table");
  }

  // 4. MySQL routine local variable hover & jump
  {
    const std::string mySql = "CREATE PROCEDURE p_cnt() BEGIN DECLARE v_cnt INT DEFAULT 0; SET v_cnt = v_cnt + 1; END";
    const sc::LanguageOptions myOpts;
    const sc::NameResolutionContext myNames{"app", "app", sc::Dialect::MySQL};
    const auto refPos = mySql.find("SET v_cnt") + 5;
    const auto varRes = sc::inspectSqlSymbolInScript(sc::Dialect::MySQL, mySql, myOpts, nullptr, myNames, refPos);
    check(varRes.kind == sc::SqlSymbolKind::Variable && varRes.canJumpToDefinition,
          "mysql-hover-local-var", "expected MySQL local variable hover and jump");
  }

  if (gFailures > 0) {
    std::cerr << gFailures << " symbol hover/object check(s) failed\n";
    return 1;
  }
  std::cout << "symbol_hover_objects_test: all checks passed\n";
  return 0;
}
