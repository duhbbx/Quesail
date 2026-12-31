#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"
#include <cstdint>

namespace quesail::sql::compiler::routine_detail {

auto RoutineParser::statement(bool eventBody, ProceduralSymbolId bulkIndex) -> std::uint32_t {
    if (++depth > lexed.options.limits.nesting)
      fail("procedural statement nesting exceeded",
           DiagnosticCode::ResourceLimit);
    struct DepthGuard {
      std::size_t &depth;
      ~DepthGuard() { --depth; }
    } guard{depth};
    const auto begin = token().range.begin;
    const bool my = mysql(lexed.dialect);
    const bool mariaPl = mariaOracle();
    const bool mysqlPsm = my && !mariaPl;
    const bool plLoop = dialectRoutineTraits(lexed.dialect).isPostgresEngine || dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaPl;
    const bool tsqlBeginTransaction = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("BEGIN") &&
        (is("TRAN", 1) || is("TRANSACTION", 1) || is("DISTRIBUTED", 1));
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && !jumpTargets.empty() && atCompletionSite()) {
      completionSite->statement = true;
      completionSite->sqlServerLoopJump = true;
    }
    const bool firebirdSession = firebird() &&
        ((is("SET") && (is("DECFLOAT", 1) || is("TIME", 1))) || (is("ALTER") && is("SESSION", 1)));
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = begin;
    if (firebird()) {
      n.loopLabel = loopLabel(false, false);
      if (is("BEGIN")) return block();
      if (eat("IN")) {
        CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
        need("AUTONOMOUS");
        need("TRANSACTION");
        completionKeywords({"DO"});
        need("DO");
        n.kind = ProceduralKind::FirebirdAutonomousTransaction;
        n.children.push_back(statement());
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("EXCEPTION")) {
        CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
        firebirdRaise(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (eat("DECLARE")) fail("Firebird declarations belong before the module BEGIN");
      if (eat("FOR")) {
        CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin);
        firebirdQueryFor(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("EXECUTE") && (is("STATEMENT", 1) ||
          (completionSite && token(1).range.begin == completionSite->offset && !is("PROCEDURE", 1)))) {
        CstSpanGuard sqlGuard(*this, cst::SyntaxKind::EmbeddedSqlStatement, begin);
        take();
        n.kind = ProceduralKind::ExecuteDynamic;
        firebirdDynamicCommand(n, false);
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("OPEN") || is("FETCH") || is("CLOSE")) {
        CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
        firebirdCursorStatement(n);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("LEAVE") || is("BREAK") || is("CONTINUE")) {
        CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
        loopJump(n, false);
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("IF") || is("WHILE")) {
        CstSpanGuard ctrlGuard(*this, is("IF") ? cst::SyntaxKind::IfStatement : cst::SyntaxKind::LoopStatement, begin);
        n.kind = eat("IF") ? ProceduralKind::If : ProceduralKind::While;
        if (n.kind == ProceduralKind::While) need("WHILE");
        need("(");
        n.expression = expressionUntil({")"});
        need(")");
        if (n.kind == ProceduralKind::If) {
          completionKeywords({"THEN"});
          need("THEN");
          n.children.push_back(statement());
          completionKeywords({"ELSE"});
          if (eat("ELSE")) n.otherwise.push_back(statement());
        } else {
          completionKeywords({"DO"});
          need("DO");
          beginLoop(n);
          n.children.push_back(statement());
          jumpTargets.pop_back();
        }
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("SUSPEND") || is("EXIT")) {
        CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
        if (eat("SUSPEND")) {
          if (out.model.function || out.model.firebirdModule->outputs.empty())
            fail("Firebird SUSPEND requires a procedure or block with output parameters",
                 DiagnosticCode::InvalidQueryShape);
          n.kind = ProceduralKind::FirebirdSuspend;
        } else {
          need("EXIT");
          n.kind = ProceduralKind::FirebirdExit;
        }
        need(";");
        n.origin.end = tokens[at - 1].range.end;
        return node(std::move(n));
      }
      if (is("RETURN") && !out.model.function) fail("use EXIT to leave a Firebird procedure or block");
      if (is("NULL") || is("DO") || is("CALL") || is("CASE") || (is("SET") && !firebirdSession))
        fail("this construct is unavailable as a Firebird PSQL statement");
    }
    n.loopLabel = loopLabel(mysqlPsm, plLoop && !mariaPl);
    if ((is("BEGIN") && !tsqlBeginTransaction) || (!mariaPl && (mysqlBlockLabelAhead() || hasLabel())) ||
        (is("DECLARE") && !dialectRoutineTraits(lexed.dialect).isSqlServerEngine)) {
      auto id = block();
      if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine)
        eat(";");
      else
        need(";");
      return id;
    }
    const bool tsqlCursorDeclaration = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("DECLARE") &&
        token(1).kind != TokenKind::Parameter &&
        (is("CURSOR", 2) || is("INSENSITIVE", 2) || is("SCROLL", 2));
    if (tsqlCursorDeclaration && completionSite && begin < completionSite->offset &&
        completionSite->sqlServerDeclaredCursors.size() < 1024)
      completionSite->sqlServerDeclaredCursors.emplace(token(1).value, is("GLOBAL", 3));
    const bool tsqlCursor = dialectRoutineTraits(lexed.dialect).isSqlServerEngine &&
        (tsqlCursorDeclaration || is("OPEN") || is("FETCH") || is("CLOSE") || is("DEALLOCATE") ||
         (is("SET") && token(1).kind == TokenKind::Parameter && is("=", 2) && is("CURSOR", 3)));
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("DECLARE") &&
        token(1).kind == TokenKind::Parameter &&
        (is("TABLE", 2) || (is("AS", 2) && is("TABLE", 3)))) {
      CstSpanGuard varGuard(*this, cst::SyntaxKind::VarDecl, begin);
      n.kind = ProceduralKind::SqlServerTableDeclaration;
      n.expression = statementExpression();
      statementEnd();
      n.origin.end = tokens[at - 1].range.end;
      return node(std::move(n));
    }
    if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("DECLARE") && !tsqlCursorDeclaration) {
      const auto old = pendingDeclarations.size();
      variableDeclaration(true);
      while (eat(",")) variableDeclaration(false);
      const auto first = pendingDeclarations.begin() + old;
      if (first + 1 == pendingDeclarations.end()) {
        const auto id = *first;
        pendingDeclarations.resize(old);
        return id;
      }
      n.kind = ProceduralKind::Block;
      n.children.assign(first, pendingDeclarations.end());
      pendingDeclarations.resize(old);
      n.origin.end = tokens[at - 1].range.end;
      for (const auto id : n.children)
        out.model.symbols[out.model.nodes[id].syntax.target].origin.end = token().range.begin;
      return node(std::move(n));
    }
    if (my && is("HANDLER"))
      fail("HANDLER is not permitted inside MySQL or MariaDB stored programs", DiagnosticCode::InvalidQueryShape);
    if (my && (is("LOCK") || is("UNLOCK")) && (is("TABLES", 1) || is("TABLE", 1)))
      fail("LOCK TABLES and UNLOCK TABLES are unavailable in MySQL-family stored programs",
           DiagnosticCode::InvalidQueryShape);
    const bool nativeMySql = dialectRoutineTraits(lexed.dialect).isMySqlEventDialect;
    const bool restrictedMySql = nativeMySql && (out.model.function || out.model.mySqlTrigger);
    const bool mysqlStandaloneQuery = [&] {
      if (!dialectRoutineTraits({lexed.dialect, lexed.options.extension}).isExactMySqlProfile) return false;
      std::size_t lead = 0;
      while (lead < lexed.options.limits.nesting && is("(", lead)) ++lead;
      return is("TABLE", lead) || (is("VALUES", lead) && is("ROW", lead + 1)) ||
             (lead && (is("SELECT", lead) || is("WITH", lead)));
    }();
    if (nativeMySql && (is("USE") || (is("ALTER") && is("VIEW", 1)) ||
                        (is("LOAD") && (is("DATA", 1) || is("XML", 1)))))
      fail(token().value + " is unavailable in MySQL-family stored programs", DiagnosticCode::InvalidQueryShape);
    const bool mysqlAlterTable = nativeMySql && is("ALTER") && is("TABLE", 1);
    const bool mysqlTempTableDdl = nativeMySql && ((is("CREATE") && is("TEMPORARY", 1) && is("TABLE", 2)) || (is("DROP") && is("TEMPORARY", 1) && (is("TABLE", 2) || is("TABLES", 2))));
    const bool mysqlTableDdl = mysqlTempTableDdl || (nativeMySql && !restrictedMySql && ((is("CREATE") && is("TABLE", 1)) || (is("DROP") && (is("TABLE", 1) || is("TABLES", 1))) || (is("RENAME") && is("TABLE", 1))));
    const bool triggerDdl = out.model.mySqlTrigger && (((is("CREATE") || (is("DROP") && !is("PREPARE", 1))) && !is("TEMPORARY", 1)) || is("ALTER") || is("RENAME"));
    if (restrictedMySql && (is("TRUNCATE") || is("FLUSH") || mysqlAlterTable || triggerDdl))
      fail("implicit commit is unavailable inside a MySQL-family stored function or trigger", DiagnosticCode::InvalidQueryShape);
    const bool mysqlInspection = nativeMySql && (is("SHOW") || is("DESCRIBE") || is("DESC") || is("EXPLAIN"));
    const bool mysqlDo = is("DO") &&
        hasFeatureGrammar({lexed.dialect, lexed.options.extension}, SqlFeature::MySqlDo);
    const bool tsqlTransaction = dialectRoutineTraits(lexed.dialect).isSqlServerEngine &&
        (tsqlBeginTransaction || is("COMMIT") || is("ROLLBACK") || is("SAVE"));
    // Keep the bare procedure commands as SQL nodes so transaction
    // lowering owns their semantics and original source positions.
    const bool gaussTransaction = out.model.gaussProcedure && (is("COMMIT") || is("ROLLBACK")) && is(";", 1);
    const bool splTransaction = out.model.edbSpl && (is("COMMIT") || is("ROLLBACK") || is("SAVEPOINT"));
    // Keep Oracle control statements as nested SQL nodes. The transaction
    // parser validates the control form and owns the savepoint identifier.
    if (dialectRoutineTraits(lexed.dialect).isOracleEngine && is("SET") && completionSite &&
        token(1).range.begin == completionSite->offset)
      completionSite->keywords = {"TRANSACTION"};
    const bool oracleTransaction = dialectRoutineTraits(lexed.dialect).isOracleEngine &&
        (is("COMMIT") || is("ROLLBACK") || is("SAVEPOINT") || (is("SET") && is("TRANSACTION", 1)));
    const bool transaction = tsqlTransaction || splTransaction || gaussTransaction || oracleTransaction ||
        (my && ((is("START") && is("TRANSACTION", 1)) || is("COMMIT") || is("ROLLBACK")));
    if (transaction && restrictedMySql)
      fail("transaction control is unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    if (tsqlTransaction && out.model.function)
      fail("transaction control is unavailable in a T-SQL function", DiagnosticCode::InvalidQueryShape);
    const bool tsqlExec = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && (is("EXEC") || is("EXECUTE"));
    const bool tsqlXmlWrite = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("SET") &&
                              token(1).kind == TokenKind::Parameter && is(".", 2);
    const bool tsqlSet = dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("SET") &&
        (out.model.anonymousBlock || sqlServerSetSpelling(structuralSpelling(token(1)), false) ||
         (is("STATISTICS", 1) && sqlServerSetSpelling(structuralSpelling(token(2)), true)));
    const bool pgCursor = dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.edbSpl &&
        (is("OPEN") || is("FETCH") || is("CLOSE") || is("MOVE")) &&
        !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool pgNotification = dialectRoutineTraits(lexed.dialect).isPostgresEngine &&
        (is("LISTEN") || is("NOTIFY") || is("UNLISTEN")) &&
        (token(1).kind == TokenKind::Word || token(1).kind == TokenKind::Identifier || is("*", 1));
    const bool cursor = pgCursor || ((my || dialectRoutineTraits(lexed.dialect).isOracleEngine || out.model.edbSpl) &&
                        (is("OPEN") || is("FETCH") || is("CLOSE")));
    const bool signal = my && (is("SIGNAL") || is("RESIGNAL"));
    const bool preparedDialect=dialectRoutineTraits(lexed.dialect).isMySqlEventDialect;
    const bool prepared=preparedDialect && (is("PREPARE") || is("EXECUTE") || is("DEALLOCATE") ||
        (is("DROP") && (is("PREPARE",1) || (completionSite && token(1).range.begin==completionSite->offset))));
    if (prepared && restrictedMySql)
      fail("dynamic prepared statements are unavailable in stored functions and triggers", DiagnosticCode::InvalidQueryShape);
    const bool pgExecute = dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.edbSpl && is("EXECUTE") &&
                           !is(":=", 1) && !is("=", 1) && !is(".", 1);
    const bool oracleExecute = (dialectRoutineTraits(lexed.dialect).isOracleEngine || out.model.edbSpl) && is("EXECUTE") &&
        (is("IMMEDIATE", 1) || (completionSite && token(1).range.begin == completionSite->offset));
    const bool firebirdExecuteProcedure = firebird() && is("EXECUTE") && is("PROCEDURE", 1);
    if (mariaPl && (is("REPEAT") || is("LEAVE") || is("ITERATE")))
      fail("MariaDB Oracle-mode loops use LOOP, EXIT and CONTINUE");
    if ((!plLoop && (is("FOR") || is("EXIT") ||
                     (!dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("CONTINUE")))) ||
        (!plLoop && !my && is("LOOP")) || (!my && (is("REPEAT") || is("LEAVE") || is("ITERATE"))) ||
        (!prepared && !tsqlExec && !pgExecute && !oracleExecute && !firebirdExecuteProcedure &&
         (is("EXECUTE") || is("EXEC"))) || (!cursor && !tsqlCursor && (is("OPEN") || is("FETCH") || is("CLOSE"))) ||
        (!dialectRoutineTraits(lexed.dialect).isPostgresEngine && !dialectRoutineTraits(lexed.dialect).isOracleEngine && !mariaPl && is("RAISE") && !is(";", 1)) ||
        (!signal && (is("SIGNAL") || is("RESIGNAL"))) ||
        (!transaction && (is("COMMIT") || is("ROLLBACK"))))
      fail("procedural construct " + token().value +
               " requires a dedicated control-flow/exception/transaction "
               "mapping",
           DiagnosticCode::UnsupportedSyntax);
    if (cursor) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      if (my) cursorStatement(n);
      else if (pgCursor) postgresCursorStatement(n);
      else oracleCursorStatement(n);
    } else if (signal) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      mysqlSignal(n);
    } else if (my && is("GET")) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      getMySqlDiagnostics(n);
    } else if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && token().kind == TokenKind::Word &&
        token(1).kind == TokenKind::Word && is("SET") && is("NOCOUNT", 1)) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      if (out.model.function)
        fail("SET NOCOUNT is unavailable in T-SQL functions");
      take();
      take();
      if (token().kind != TokenKind::Word || (!is("ON") && !is("OFF")))
        fail("SET NOCOUNT requires ON or OFF");
      n.kind = eat("ON") ? ProceduralKind::SetNoCountOn : ProceduralKind::SetNoCountOff;
      if (n.kind == ProceduralKind::SetNoCountOff)
        need("OFF");
      eat(";");
    } else if (eat("IF")) {
      CstSpanGuard ifGuard(*this, cst::SyntaxKind::IfStatement, begin);
      n.kind = ProceduralKind::If;
      const bool tsql = dialectRoutineTraits(lexed.dialect).isSqlServerEngine;
      n.expression = tsql ? sqlServerControlPredicate() : expressionUntil({"THEN"});
      if (completionRecovery && (dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaPl || out.model.mySqlTrigger ||
                                 out.model.sqlServerTrigger) && token().kind == TokenKind::End) {
        n.origin.end = n.expression.end;
        return node(std::move(n));
      }
      if (tsql) {
        n.children.push_back(statement());
        if (eat("ELSE"))
          n.otherwise.push_back(statement());
        eat(";");
      } else {
        need("THEN");
        n.children = list({"ELSE", "ELSEIF", "ELSIF", "END"}, RoutineEnd::If);
        std::vector<ProceduralAstNode> alternatives;
        while (is("ELSIF") || is("ELSEIF")) {
          if ((mysqlPsm && !is("ELSEIF")) ||
              ((dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaPl) && !is("ELSIF")))
            fail("this dialect uses a different ELSIF/ELSEIF spelling");
          if (alternatives.size() >=
              std::min<std::size_t>(256, lexed.options.limits.nesting))
            fail("conditional alternative budget exceeded",
                 DiagnosticCode::ResourceLimit);
          ProceduralAstNode branch;
          branch.kind = ProceduralKind::If;
          branch.scope = scope;
          branch.origin.begin = take().range.begin;
          branch.expression = expressionUntil({"THEN"});
          need("THEN");
          branch.children = list({"ELSE", "ELSIF", "ELSEIF", "END"}, RoutineEnd::If);
          alternatives.push_back(std::move(branch));
        }
        if (eat("ELSE"))
          n.otherwise = list({"END"}, RoutineEnd::If);
        need("END");
        need("IF");
        need(";");
        for (auto it = alternatives.rbegin(); it != alternatives.rend(); ++it) {
          it->otherwise = std::move(n.otherwise);
          it->origin.end = tokens[at - 1].range.end;
          n.otherwise = {node(std::move(*it))};
        }
      }
    } else if (eat("CASE")) {
      caseStatement(n);
    } else if (eat("FOR")) { CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin); if (queryForAhead()) queryFor(n); else numericFor(n);
    } else if (routineTraits().supportsOracleCompatForall && is("FORALL") && !is(":=", 1) && !is("=", 1)) {
      CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin);
      n.origin.end = take().range.end;
      oracleForall(n);
    } else if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && eat("FOREACH")) {
      CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin);
      postgresArrayFor(n);
    } else if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && is("GET") &&
               (is("DIAGNOSTICS", 1) || is("CURRENT", 1) || is("STACKED", 1))) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      getDiagnostics(n);
    } else if (postgresDiagnosticWord("ASSERT")) { CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin); take(); postgresAssert(n);
    } else if (mariaPl && eat("RAISE")) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      if (is(";")) n.kind = ProceduralKind::Rethrow;
      else { n.kind = ProceduralKind::MySqlSignal; n.conditions.push_back(mariaPlCondition(false)); }
      need(";");
    } else if (postgresDiagnosticWord("RAISE") || (dialectRoutineTraits(lexed.dialect).isOracleEngine && is("RAISE"))) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      take();
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && !is(";")) postgresRaise(n);
      else if (dialectRoutineTraits(lexed.dialect).isOracleEngine && !is(";")) {
        const auto origin = token().range;
        n.conditions.push_back({ExceptionConditionKind::Named, qualified(), {}, origin});
        n.kind = ProceduralKind::Rethrow; need(";");
      } else {
        if (!handlerDepth) fail("bare RAISE requires an active exception handler", DiagnosticCode::InvalidQueryShape);
        n.kind = ProceduralKind::Rethrow; need(";");
      }
    } else if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && token().kind == TokenKind::Word && eat("PRINT")) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      if (out.model.function)
        failAt(tokens[at - 1].range, "PRINT is not allowed in SQL Server functions",
               DiagnosticCode::InvalidQueryShape);
      n.kind = ProceduralKind::TsqlPrint;
      n.expression = statementExpression(true);
      statementEnd(true);
    } else if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("THROW")) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      tsqlThrow(n);
    } else if (eat("REPEAT")) { CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin); n.kind = ProceduralKind::Repeat; beginLoop(n); n.children = list({"UNTIL", "END"}); if (n.children.empty()) fail("REPEAT requires at least one body statement"); need("UNTIL"); n.expression = expressionUntil({"END"}); endLoop(n, "REPEAT");
    } else if (eat("LOOP")) { CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin); n.kind = ProceduralKind::Loop; beginLoop(n); n.children = list({"END"}, RoutineEnd::Loop); if (my && n.children.empty()) fail("MySQL LOOP requires a body statement"); endLoop(n, "LOOP");
    } else if (is("EXIT") || is("CONTINUE") || is("LEAVE") || is("ITERATE") ||
               (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("BREAK"))) {
      CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectStatement, begin);
      loopJump(n, mysqlPsm);
    } else if (eat("WHILE")) { CstSpanGuard loopGuard(*this, cst::SyntaxKind::LoopStatement, begin); n.kind = ProceduralKind::While;
      beginLoop(n);
      const bool tsql = dialectRoutineTraits(lexed.dialect).isSqlServerEngine;
      n.expression = tsql ? sqlServerControlPredicate() :
          expressionUntil({mysqlPsm ? "DO" : "LOOP"});
      if (tsql) {
        if (completionRecovery && out.model.sqlServerTrigger && token().kind == TokenKind::End) {
          jumpTargets.pop_back();
          n.origin.end = n.expression.end;
          return node(std::move(n));
        }
        n.children.push_back(statement());
        eat(";");
        jumpTargets.pop_back();
      } else {
        need(mysqlPsm ? "DO" : "LOOP");
        const auto closingKeyword = mysqlPsm ? RoutineEnd::While : RoutineEnd::Loop;
        n.children = list({"END"}, closingKeyword);
        endLoop(n, std::string(routineEndKeyword(closingKeyword)));
      }
    } else if (oracleExecute) {
      CstSpanGuard sqlGuard(*this, cst::SyntaxKind::EmbeddedSqlStatement, begin);
      take();
      completionKeywords({"IMMEDIATE"});
      need("IMMEDIATE");
      n.kind = ProceduralKind::ExecuteDynamic;
      oracleDynamicCommand(n, false, bulkIndex != 0);
      statementEnd();
    } else if (pgExecute) {
      CstSpanGuard sqlGuard(*this, cst::SyntaxKind::EmbeddedSqlStatement, begin);
      need("EXECUTE");
      n.kind = ProceduralKind::ExecuteDynamic;
      postgresDynamicCommand(n, true);
      need(";");
    } else if (eat("RETURN")) {
      CstSpanGuard retGuard(*this, cst::SyntaxKind::ReturnStatement, begin);
      if (out.model.mySqlTrigger)
        failAt(tokens[at - 1].range, "RETURN is unavailable in MySQL triggers; use LEAVE for a labeled block",
               DiagnosticCode::InvalidQueryShape);
      const bool pg = dialectRoutineTraits(lexed.dialect).isPostgresEngine;
      n.kind = ProceduralKind::Return;
      if (pg && completionSite && completionSite->offset == token().range.begin && out.model.postgresSetReturning)
        completionSite->keywords = {"NEXT", "QUERY"};
      if (pg && (is("NEXT") || is("QUERY"))) {
        if (!out.model.postgresSetReturning)
          fail("RETURN NEXT and RETURN QUERY require a set-returning function", DiagnosticCode::InvalidQueryShape);
        n.kind = eat("NEXT") ? ProceduralKind::ReturnNext : ProceduralKind::ReturnQuery;
        if (n.kind == ProceduralKind::ReturnQuery) {
          need("QUERY");
          if (completionSite && completionSite->offset == token().range.begin)
            completionSite->returnQueryStart = true;
        }
      }
      if (my && out.model.function && (is("SELECT") || is("WITH")))
        fail("a query in RETURN must be parenthesized as a scalar subquery");
      if (n.kind == ProceduralKind::ReturnQuery && eat("EXECUTE"))
        postgresDynamicCommand(n, false);
      else if (!is(";") && !(dialectRoutineTraits(lexed.dialect).isSqlServerEngine &&
               (sqlServerScalarStops().count(structuralSpelling(token())) ||
                token().kind == TokenKind::End)))
        n.expression = statementExpression(true);
      statementEnd(true);
      const bool value = n.expression.begin != n.expression.end;
      if (pg && n.kind == ProceduralKind::ReturnQuery && !value)
        fail("RETURN QUERY requires a row-producing SQL statement");
      if (pg && n.kind == ProceduralKind::ReturnNext &&
          value == postgresRoutineHasOutputParameters(out.model))
        fail(value ? "RETURN NEXT with output parameters takes no expression"
                   : "RETURN NEXT requires a value without output parameters",
             DiagnosticCode::InvalidQueryShape);
      if (n.kind == ProceduralKind::Return && functionContext()) {
        const bool bare = pg && postgresFunctionAllowsBareReturn(out.model);
        if (bare == value)
          fail(bare ? "this PostgreSQL function requires RETURN without an expression"
                    : "scalar function RETURN requires a value",
               bare ? DiagnosticCode::InvalidQueryShape : DiagnosticCode::ExpectedToken);
      }
      if (!functionContext() && value && !dialectRoutineTraits(lexed.dialect).isSqlServerEngine)
        fail("procedure RETURN values are dialect-specific", DiagnosticCode::UnsupportedSyntax);
    } else if (my && is("DO") && is("0", 1) && (is(";", 2) || (eventBody && token(2).kind == TokenKind::End))) {
      n.kind = ProceduralKind::Null;
      need("DO");
      need("0");
      if (!eventBody || token().kind != TokenKind::End) need(";");
    } else if (eat("NULL")) {
      n.kind = ProceduralKind::Null;
      need(";");
    } else if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && eat("PERFORM")) {
      CstSpanGuard sqlGuard(*this, cst::SyntaxKind::EmbeddedSqlStatement, begin);
      n.kind = ProceduralKind::Sql;
      n.discardRows = true;
      n.expression = statementExpression();
      if (n.expression.begin == n.expression.end) fail("PERFORM requires a query expression");
      statementEnd();
    } else if (is("SELECT") || is("INSERT") || is("UPDATE") || is("DELETE") ||
               (mysql(lexed.dialect) && is("REPLACE")) ||
               ((out.model.mysqlEvent || nativeMySql) && is("TRUNCATE")) || mysqlDo || mysqlInspection ||
               mysqlStandaloneQuery || mysqlAlterTable || mysqlTableDdl ||
               is("WITH") || is("CALL") || is("MERGE") || firebirdExecuteProcedure || firebirdSession ||
               (dialectRoutineTraits(lexed.dialect).isPostgresEngine &&
                ((is("WAIT") && is("FOR", 1)) ||
                 (is("REFRESH") && is("MATERIALIZED", 1) && is("VIEW", 2) &&
                  !is(":=", 3) && !is("=", 3)) ||
                 (is("ALTER") && is("SYSTEM", 1) && usesCoreSqlGrammar(lexed.options.extension)) ||
                 ((is("REPACK") || is("REINDEX")) && !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               ((dialectRoutineTraits(lexed.dialect).isOracleEngine || dialectRoutineTraits(lexed.dialect).isPostgresEngine) &&
                is("LOCK") && (is("TABLE", 1) || (dialectRoutineTraits(lexed.dialect).isPostgresEngine &&
                     !is(":=", 1) && !is("=", 1) && !is(".", 1)))) ||
               transaction || prepared || tsqlExec || tsqlCursor || pgNotification || tsqlXmlWrite || tsqlSet) {
      CstSpanGuard sqlGuard(*this, (is("CALL") || firebirdExecuteProcedure || tsqlExec) ? cst::SyntaxKind::CallStatement : cst::SyntaxKind::EmbeddedSqlStatement, begin);
      n.kind = ProceduralKind::Sql;
      if (dameng() && is("CALL")) n.oracleProcedureInvocation = OracleProcedureInvocation::ExplicitCall;
      if (tsqlXmlWrite) n.sqlServerOperation = SqlServerScalarOperator::XmlModify;
      const auto first = at;
      n.expression = statementExpression();
      const auto end = at;
      if (prepared) preparedCompletion(first,end);
      at = first;
      if (firebirdExecuteProcedure) {
        n.firebirdProcedureCall = true;
        firebirdProcedureTargets(n, end);
      } else {
        if ((firebird() || (dialectRoutineTraits(lexed.dialect).isPostgresEngine && !out.model.edbSpl)) &&
            (is("INSERT") || is("UPDATE") || is("DELETE") || is("MERGE") || is("WITH")))
          firebirdReturningTargets(n, end);
        if (!n.firebirdReturningInto)
          selectTargets(n, first, end);
      }
      at = end;
      if (!eventBody || token().kind != TokenKind::End) statementEnd();
    } else if (oracleIndexedFieldWrite(n) || oracleCollectionWrite(n) || oracleProcedureInvocation(n)) {
      // Its arguments are bound with the enclosing procedural scope.
    } else if (my && eat("SET")) {
      return mysqlSetAssignments(std::move(n), eventBody);
    } else {
      CstSpanGuard assignGuard(*this, cst::SyntaxKind::AssignStatement, begin);
      const bool set = eat("SET");
      const bool tsql = dialectRoutineTraits(lexed.dialect).isSqlServerEngine;
      if (!set && (mysqlPsm || tsql))
        fail("use SET for a variable assignment");
      if (tsql && token().kind != TokenKind::Parameter)
        fail("expected a local SQL Server variable beginning with @");
      n.target = scalarTarget("assignment", &n);
      if (tsql) {
        const auto operation = token().kind == TokenKind::Symbol ? sqlServerScalarOperator(token().value) : std::nullopt;
        if (!operation) fail("expected a SQL Server assignment operator");
        n.sqlServerOperation = *operation;
        take();
      } else if (mariaPl && !set) {
        need(":=");
      } else if (!eat("=") && (firebird() || !eat(":="))) {
        fail("expected assignment operator");
      }
      n.kind = ProceduralKind::Assign;
      n.expression = statementExpression(true);
      statementEnd(true);
    }
    n.origin.end = tokens[at - 1].range.end;
    return node(std::move(n));
  }

void RoutineParser::parameters(std::vector<ProceduralSymbolId> &parameters, bool oracleLocal) {
    const bool tsql = dialectRoutineTraits(lexed.dialect).isSqlServerEngine;
    const bool parens = eat("(");
    std::optional<CstSpanGuard> paramGuard;
    if (parens) paramGuard.emplace(*this, cst::SyntaxKind::ParameterList, tokens[at - 1].range.begin);
    if (tsql && !parens && !out.model.function && atCompletionSite() && token().kind != TokenKind::Parameter)
      return; // WITH / AS are legal here on a parameterless procedure.
    if (!parens && (!tsql || is("AS") || is("WITH")))
      return;
    if (parens && eat(")")) {
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine)
        failAt(tokens[at - 1].range, "omit the parameter list for an Oracle routine without parameters",
               DiagnosticCode::ExpectedToken);
      return;
    }
    bool variadicInputSeen = false;
    while (token().kind != TokenKind::End) {
      if (dameng() && parameters.size() >= damengModuleParameterLimit)
        fail("a Dameng module accepts at most 2100 parameters", DiagnosticCode::InvalidQueryShape);
      ProceduralSymbol p;
      p.kind = SymbolKind::Parameter;
      p.origin.begin = token().range.begin;
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine) {
        postgresParameter(p);
        if (variadicInputSeen && p.mode != ParameterMode::Out)
          failAt({p.origin.begin, p.type.origin.end}, "VARIADIC must be the last input parameter",
                 DiagnosticCode::InvalidQueryShape);
        if (p.postgresVariadic) {
          variadicInputSeen = true;
          const auto &parts = p.type.name;
          const auto name = parts.empty() ? std::string_view{} : std::string_view(parts.back());
          const bool polymorphic = (parts.size() == 1 || (parts.size() == 2 && parts.front() == "pg_catalog")) &&
              (name == "any" || name == "anyarray" || name == "anycompatiblearray");
          const auto type = resolveDeclaredType(p.type, lexed.dialect, TypeUse::Signature).type;
          if (!p.type.arrayDimensions && !polymorphic && type.family != TypeFamily::Unknown)
            failAt(p.type.origin, "VARIADIC requires an array type", DiagnosticCode::InvalidQueryShape);
        }
      } else {
        if (!tsql && !dialectRoutineTraits(lexed.dialect).isOracleEngine && !mariaOracle()) {
          if (eat("INOUT"))
            p.mode = ParameterMode::InOut;
          else if (eat("OUT"))
            p.mode = ParameterMode::Out;
          else
            eat("IN");
        }
        if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && atCompletionSite())
          completionSite->sqlServerDeclarationName = true;
        if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && token().kind != TokenKind::Parameter)
          fail("expected a Transact-SQL parameter beginning with @");
        p.name = name();
        if (tsql) {
          eat("AS");
          // The type parser consumes both parts in one operation. Remember
          // the parameter slot even when the caret follows the owner dot.
          if (completionSite && (atCompletionSite() ||
              (is(".", 1) && token(2).range.begin == completionSite->offset))) {
            completionSite->sqlServerParameterType = true;
            completionSite->declarationType = true;
          }
        }
        if (dameng()) {
          p.mode = damengParameterMode();
          if (atCompletionSite()) completionSite->declarationType = true;
        } else if (dialectRoutineTraits(lexed.dialect).isOracleEngine || mariaOracle()) {
          if (eat("IN")) {
            if (eat("OUT")) p.mode = ParameterMode::InOut;
          } else if (eat("OUT"))
            p.mode = ParameterMode::Out;
        }
        if ((out.model.oraclePackageBody || oracleLocal) && p.mode != ParameterMode::In) p.nocopy = eat("NOCOPY");
        p.type = type(p.typeSource, TypeUse::Signature, nullptr, &p.typeSourceFields, false, &p.mariaDbRowType);
        if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine) {
          const auto declared = resolveDeclaredType(p.type, referenceEngineDialect(CoreReferenceEngine::SqlServer), TypeUse::Signature);
          const bool tableTypeCandidate = declared.type.family == TypeFamily::Unknown &&
              p.type.name.size() <= 2 && p.type.arguments.empty() && p.type.modifiers.empty();
          if (atCompletionSite()) {
            // Only narrow the alternatives with positive catalog evidence.
            // Unknown user types still need useful offline completions.
            const auto known = tableTypeCandidate && catalog && resolution
                ? catalog->findSqlServerType(*resolution, p.type.name) : std::nullopt;
            const bool table = known && known->sqlServerTableType;
            const bool allowReadOnly = tableTypeCandidate && lexed.options.sqlServerAtLeast(10) &&
                                       (!known || table);
            if (allowReadOnly) completionKeywords({"READONLY"});
            completionSite->sqlServerNeedsReadOnly = table && allowReadOnly;
            if (!table && !out.model.function) completionSite->keywords.emplace_back("OUTPUT");
          }
          if (eat("READONLY")) {
            if (!lexed.options.sqlServerAtLeast(10))
              failAt(tokens[at - 1].range, "table-valued parameters require SQL Server 2008 or later",
                     DiagnosticCode::UnsupportedVersion);
            if (!tableTypeCandidate || p.mode != ParameterMode::In)
              failAt(tokens[at - 1].range, "READONLY requires a named table type and an input parameter",
                     DiagnosticCode::InvalidQueryShape);
            p.sqlServerReadOnly = p.sqlServerTableVariable = true;
            if (is("OUTPUT") || is("OUT"))
              fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
          }
        }
        if (!tsql && (eat("OUTPUT") || eat("OUT"))) p.mode = ParameterMode::InOut;
      }
      p.record = p.mariaDbRowType || (p.typeSourceFields.empty() && recordType(p.type, p.typeSource));
      resolveOracleVariableType(p);
      if ((!tsql && (eat("DEFAULT") || eat(":="))) || (!mariaOracle() && eat("="))) {
        if (mariaOracle() && !lexed.options.mariaDbAtLeast(11, 8))
          failAt(tokens[at - 1].range, "MariaDB routine parameter defaults require 11.8", DiagnosticCode::UnsupportedVersion);
        if (p.sqlServerReadOnly)
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
        p.initializer = expressionUntil(dialectRoutineTraits(lexed.dialect).isSqlServerEngine ?
            std::set<std::string>{",", ")", "AS", "WITH", "READONLY", "OUT", "OUTPUT"} : std::set<std::string>{",", ")"});
        if (dialectRoutineTraits(lexed.dialect).isSqlServerEngine && is("READONLY"))
          fail("a table-valued parameter cannot have a scalar default", DiagnosticCode::InvalidQueryShape);
      }
      // In @p INT = 0 OUTPUT, OUTPUT qualifies the formal, not the
      // default expression. WITH starts a separate module option list.
      if (tsql && (is("OUTPUT") || is("OUT"))) {
        if (out.model.function)
          fail("T-SQL function parameters cannot be OUTPUT", DiagnosticCode::InvalidQueryShape);
        take();
        p.mode = ParameterMode::InOut;
        if (is("READONLY")) fail("a table-valued parameter cannot be declared OUTPUT", DiagnosticCode::InvalidQueryShape);
      }
      p.origin.end = token().range.begin;
      parameters.push_back(declare(p));
      if (!eat(","))
        break;
    }
    if (parens)
      need(")");
  }

auto RoutineParser::postgresRoutineLanguage(std::string *externalName, SourceRange *externalOrigin) -> PostgresParsedLanguage {
    if (out.model.anonymousBlock && !edbProfile())
      completionKeywords({"plpgsql"});
    else if (edbProfile())
      completionKeywords({"SQL", "plpgsql", "edbspl", "c", "internal"});
    else
      completionKeywords({"SQL", "plpgsql", "c", "internal"});
    postgresLanguageWritten = true;
    if (edbProfile() && (is("EDBSPL") ||
        ((token().kind == TokenKind::Identifier || token().kind == TokenKind::String) &&
         asciiUpper(token().value) == "EDBSPL"))) {
      take();
      out.model.edbSpl = true;
      return PostgresParsedLanguage::PlPgSql;
    }
    if (eat("SQL")) return PostgresParsedLanguage::Sql;
    if (eat("PLPGSQL")) return PostgresParsedLanguage::PlPgSql;
    if (token().kind == TokenKind::String || token().kind == TokenKind::Identifier) {
      const auto language = asciiUpper(token().value);
      if (language == "SQL" || language == "PLPGSQL") {
        take();
        return language == "SQL" ? PostgresParsedLanguage::Sql : PostgresParsedLanguage::PlPgSql;
      }
    }
    if (!out.model.anonymousBlock &&
        dialectRoutineTraits({lexed.dialect, lexed.options.extension}).supportsPostgresExternalRoutine &&
        (token().kind == TokenKind::Word || token().kind == TokenKind::Identifier ||
         token().kind == TokenKind::String) &&
        !token().value.empty()) {
      const auto tok = take();
      std::string lower = tok.value;
      for (char &ch : lower) {
        if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
      }
      if (externalName) *externalName = std::move(lower);
      if (externalOrigin) *externalOrigin = tok.range;
      return PostgresParsedLanguage::External;
    }
    fail("this routine compiler supports LANGUAGE SQL and LANGUAGE plpgsql",
         DiagnosticCode::UnsupportedSyntax);
  }

void RoutineParser::dynamicDestinationList(std::vector<ProceduralWriteTarget> &targets, std::string_view action,
                              bool oracleBulk) {
    do {
      if (targets.size() >= lexed.options.limits.columnsPerQuery)
        fail("dynamic SQL target count exceeds the column limit", DiagnosticCode::ResourceLimit);
      targets.push_back(dynamicDestination(action));
      const auto range = targets.back().origin;
      if (oracleBulk && completionSite && range.begin <= completionSite->offset && completionSite->offset < range.end)
        completionSite->oracleBulkDestination = true;
    } while (eat(","));
    if (targets.size() > 1)
      for (const auto &target : targets)
        if (target.symbol && out.model.symbols[target.symbol].record && !target.field)
          failAt(target.origin, "a record must be the sole " + std::string(action) + " target",
                 DiagnosticCode::InvalidQueryShape);
  }

auto RoutineParser::sqlRoutineStatement(bool atomic) -> std::uint32_t {
    CstSpanGuard stmtGuard(*this, (atomic && is("RETURN")) ? cst::SyntaxKind::ReturnStatement : cst::SyntaxKind::EmbeddedSqlStatement, token().range.begin);
    ProceduralAstNode n;
    n.scope = scope;
    n.origin.begin = token().range.begin;
    if (atomic && eat("RETURN")) {
      if (!out.model.function) fail("SQL procedure bodies cannot use a RETURN expression");
      n.kind = ProceduralKind::Return;
    } else {
      n.kind = ProceduralKind::Sql;
    }
    n.expression = expressionUntil(atomic ? std::set<std::string>{";", "END"}
                                          : std::set<std::string>{";"});
    n.origin.end = n.expression.end;
    if (atomic || token().kind != TokenKind::End) {
      need(";");
      n.origin.end = tokens[at - 1].range.end;
    }
    return node(std::move(n));
  }

auto RoutineParser::sqlRoutineBlock(bool atomic) -> std::uint32_t {
    ProceduralAstNode block;
    block.kind = ProceduralKind::Block;
    block.scope = scope;
    block.origin.begin = token().range.begin;
    while (token().kind != TokenKind::End && (!atomic || !is("END"))) {
      if (!atomic && eat(";")) continue;
      if (block.children.size() >= lexed.options.limits.statements)
        fail("SQL routine statement budget exceeded", DiagnosticCode::ResourceLimit);
      block.children.push_back(sqlRoutineStatement(atomic));
    }
    if (atomic) need("END");
    block.origin.end = at ? tokens[at - 1].range.end : block.origin.begin;
    return node(std::move(block));
  }

bool tryParsePostgresCorpusAttribute(const std::vector<Token> &, std::size_t &, bool, bool, std::optional<Diagnostic> &, unsigned &);
bool tryParseOracleResultCacheAttribute(const std::vector<Token> &, std::size_t &, std::optional<Diagnostic> &, bool &);
void RoutineParser::attributes(bool offerDamengEncryption) {
    const bool nativePg = dialectRoutineTraits({lexed.dialect, lexed.options.extension}).isExactPostgresProfile;
    const bool pgCorpusAttrs = dialectRoutineTraits({lexed.dialect, lexed.options.extension}).supportsPostgresCorpusAttributes;
    bool oracleResultCacheWritten = false;
    std::optional<SourceRange> incompatibleOracleAttribute;
    while (token().kind != TokenKind::End) {
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine && atCompletionSite()) {
        if (out.model.oracleSqlMacro)
          completionKeywords({"AS", "IS"});
        else {
          completionKeywords({"AS", "IS", "AUTHID"});
          if (offerDamengEncryption) completionSite->keywords.emplace_back("WITH ENCRYPTION");
          if (out.model.function && !incompatibleOracleAttribute &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionSite->keywords.emplace_back("SQL_MACRO");
        }
      }
      if (mysql(lexed.dialect) && atCompletionSite()) {
        completionKeywords({"COMMENT", "LANGUAGE SQL", "DETERMINISTIC", "NOT DETERMINISTIC",
                        "SQL SECURITY", "CONTAINS SQL", "NO SQL", "READS SQL DATA",
                        "MODIFIES SQL DATA", "BEGIN"});
        auto &words = completionSite->keywords;
        if (out.model.function) words.push_back("RETURN");
        else words.insert(words.end(), {"SELECT", "SET", "CALL", "INSERT", "UPDATE", "DELETE"});
      }
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine && atCompletionSite()) {
        auto &choices = completionSite->keywords;
        choices.clear();
        if (!postgresBodyWritten) {
          choices.emplace_back("AS");
          if ((gaussProcedureProfile() || routineTraits().supportsOpenGaussPlSqlCompat) && !postgresLanguageWritten)
            choices.emplace_back("IS");
        }
        if (!postgresLanguageWritten) choices.emplace_back("LANGUAGE");
        if (!securityModeWritten) choices.emplace_back("SECURITY");
        if (out.model.function && !postgresVolatilityWritten)
          choices.insert(choices.end(), {"IMMUTABLE", "STABLE", "VOLATILE"});
        if (out.model.function && !out.model.postgresStrict) {
          auto &words = completionSite->keywords;
          words.insert(words.end(), {"STRICT", "CALLED ON NULL INPUT", "RETURNS NULL ON NULL INPUT"});
        }
        if (routineTraits().supportsOpenGaussRoutineAttributes) {
          choices.insert(choices.end(), {"FENCED", "NOT FENCED", "SHIPPABLE", "NOT SHIPPABLE", "PACKAGE"});
          if (out.model.function) choices.emplace_back("PIPELINED");
        }
      }
      const auto &attribute = token();
      // PostgreSQL attributes may precede or follow LANGUAGE and the body.
      // Check all three positions together, including explicit VOLATILE.
      if (nativePg) {
        if (is("VOLATILE") || is("IMMUTABLE") || is("STABLE")) {
          if (!out.model.function)
            failAt(attribute.range, "volatility attributes apply to functions", DiagnosticCode::InvalidQueryShape);
          if (postgresVolatilityWritten)
            failAt(attribute.range, "duplicate or conflicting volatility attribute", DiagnosticCode::InvalidQueryShape);
          postgresVolatilityWritten = true;
        }
        if (securityModeWritten && is("SECURITY"))
          failAt(attribute.range, "duplicate or conflicting SECURITY attribute", DiagnosticCode::InvalidQueryShape);
        if (is("AUTHID") || is("DETERMINISTIC") || (is("NOT") && is("DETERMINISTIC", 1)) ||
            (is("SQL") && is("SECURITY", 1)) || is("READS") || is("MODIFIES") || is("CONTAINS") || is("NO"))
          failAt(attribute.range, "invalid PostgreSQL routine attribute", DiagnosticCode::InvalidQueryShape);
      }
      if (dialectRoutineTraits(lexed.dialect).isPostgresEngine &&
          (is("STRICT") || is("CALLED") || (is("RETURNS") && is("NULL", 1)))) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, attribute.range.begin);
        if (!out.model.function)
          failAt(attribute.range, "null-input attributes apply to functions", DiagnosticCode::InvalidQueryShape);
        if (out.model.postgresStrict)
          failAt(attribute.range, "duplicate or conflicting null-input attribute", DiagnosticCode::InvalidQueryShape);
        out.model.postgresStrict = !is("CALLED");
        if (!eat("STRICT")) {
          if (eat("RETURNS")) need("NULL");
          else need("CALLED");
          need("ON");
          need("NULL");
          need("INPUT");
        }
        continue;
      }
      if (pgCorpusAttrs) {
        std::optional<Diagnostic> extError;
        if (tryParsePostgresCorpusAttribute(tokens, at, out.model.function, routineTraits().supportsOpenGaussRoutineAttributes, extError, pgCorpusAttrMask)) {
          if (extError) failAt(extError->range, extError->message, extError->code);
          if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {attribute.range.begin, tokens[at - 1].range.end});
          continue;
        }
      }
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine) {
        std::optional<Diagnostic> extError;
        if (tryParseOracleResultCacheAttribute(tokens, at, extError, oracleResultCacheWritten)) {
          if (extError) failAt(extError->range, extError->message, extError->code);
          if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {attribute.range.begin, tokens[at - 1].range.end});
          if (!incompatibleOracleAttribute) incompatibleOracleAttribute = attribute.range;
          continue;
        }
      }
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine && eat("SQL_MACRO")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::DialectClause, attribute.range.begin);
        if (!out.model.function)
          failAt(attribute.range, "SQL_MACRO applies to Oracle functions", DiagnosticCode::InvalidQueryShape);
        if (out.model.oracleSqlMacro)
          failAt(attribute.range, "a function can specify SQL_MACRO only once", DiagnosticCode::InvalidQueryShape);
        out.model.oracleSqlMacro = oracleSqlMacro(attribute);
        continue;
      }
      CstSpanGuard attrGuard(*this, cst::SyntaxKind::OptionClause, attribute.range.begin);
      if (mysql(lexed.dialect) && eat("COMMENT")) { if (token().kind != TokenKind::String) fail("routine COMMENT requires a string literal"); out.model.comment = take().value; }
      else if (mysql(lexed.dialect) && eat("LANGUAGE")) { completionKeywords({"SQL"}); need("SQL"); out.model.explicitLanguageSql = true; }
      else if (eat("DETERMINISTIC")) { out.model.deterministic = true; out.model.volatility = "IMMUTABLE"; }
      else if (eat("NOT")) { completionKeywords({"DETERMINISTIC"}); need("DETERMINISTIC"); }
      else if (eat("SQL")) { completionKeywords({"SECURITY"}); need("SECURITY"); completionKeywords({"DEFINER", "INVOKER"}); out.model.securityDefiner = eat("DEFINER") ? true : (need("INVOKER"), false); }
      else if (eat("AUTHID")) { securityModeWritten = true; out.model.securityDefiner = eat("CURRENT_USER") ? false : (need("DEFINER"), true); }
      else if (is("SECURITY") || (edbProfile() && is("EXTERNAL") && is("SECURITY", 1))) { eat("EXTERNAL"); need("SECURITY"); completionKeywords({"DEFINER", "INVOKER"}); securityModeWritten = true; out.model.securityDefiner = eat("DEFINER") ? true : (need("INVOKER"), false); }
      else if (eat("VOLATILE")) out.model.volatility = "VOLATILE";
      else if (eat("IMMUTABLE")) { out.model.volatility = "IMMUTABLE"; out.model.deterministic = true; }
      else if (eat("STABLE")) out.model.volatility = "STABLE";
      else if (is("READS") || is("MODIFIES")) { out.model.dataAccess = is("READS") ? RoutineDataAccess::ReadsSqlData : RoutineDataAccess::ModifiesSqlData; take(); completionKeywords({"SQL DATA"}); need("SQL"); completionKeywords({"DATA"}); need("DATA"); }
      else if (eat("CONTAINS")) { completionKeywords({"SQL"}); need("SQL"); out.model.dataAccess = RoutineDataAccess::ContainsSql; }
      else if (eat("NO")) { completionKeywords({"SQL"}); need("SQL"); out.model.dataAccess = RoutineDataAccess::NoSql; }
      else break;
      if (dialectRoutineTraits(lexed.dialect).isOracleEngine && !incompatibleOracleAttribute)
        incompatibleOracleAttribute = attribute.range;
    }
    if (!out.model.oracleSqlMacro) return;
    if (incompatibleOracleAttribute)
      failAt(*incompatibleOracleAttribute, "SQL_MACRO cannot be combined with routine attributes such as AUTHID or DETERMINISTIC",
             DiagnosticCode::InvalidQueryShape);
    const auto &result = out.model.result;
    const auto type = resolveDeclaredType(result, referenceEngineDialect(CoreReferenceEngine::Oracle), TypeUse::Signature).type;
    if (!oracleMacroResultTypeAllowed(result, type))
      failAt(result.origin, "SQL_MACRO must return a character type", DiagnosticCode::InvalidQueryShape);
    if (out.model.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar) {
      for (const auto id : out.model.parameters) {
        const auto &param = out.model.symbols.at(id);
        if (oracleMacroOperandKind(param.type.name) == OracleMacroOperandKind::Relation)
          failAt(param.type.origin, "a scalar SQL macro cannot take DBMS_TF.TABLE_T", DiagnosticCode::InvalidQueryShape);
      }
    }
  }

} // namespace quesail::sql::compiler::routine_detail
