// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

bool RoutineParser::sqlServerModuleOptions() {
    if (!eat("WITH")) return false;
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
    auto &ast = out.model;
    auto *trigger = ast.sqlServerTrigger ? &*ast.sqlServerTrigger : nullptr;
    const bool dml = trigger && trigger->scope == SqlServerTriggerScope::Relation;
    const bool procedure = !trigger && !ast.function;
    const bool ownerAllowed = !trigger || dml;
    do {
      if (atCompletionSite()) {
        auto &words = completionSite->keywords;
        words.clear();
        if (!ast.sqlServerEncryption && !(dml && (trigger->nativeCompilation || ast.sqlServerSchemaBinding)))
          words.emplace_back("ENCRYPTION");
        if (procedure && !ast.sqlServerRecompile) words.emplace_back("RECOMPILE");
        if (!ast.sqlServerExecuteAs) words.emplace_back("EXECUTE AS");
        if ((ast.function || (dml && !ast.sqlServerEncryption)) && !ast.sqlServerSchemaBinding)
          words.emplace_back("SCHEMABINDING");
        if (dml && !trigger->nativeCompilation && !ast.sqlServerEncryption)
          words.emplace_back("NATIVE_COMPILATION");
        if (ast.function && !ast.sqlServerReturnsNullOnNullInput)
          words.insert(words.end(), {"RETURNS NULL ON NULL INPUT", "CALLED ON NULL INPUT"});
      }
      const auto start = token().range;
      const auto duplicate = [&] {
        failAt(start, "duplicate or conflicting SQL Server module option", DiagnosticCode::InvalidQueryShape);
      };
      if (eat("ENCRYPTION")) {
        if (ast.sqlServerEncryption || (dml && (trigger->nativeCompilation || ast.sqlServerSchemaBinding))) duplicate();
        ast.sqlServerEncryption = start;
      } else if (procedure && eat("RECOMPILE")) {
        if (ast.sqlServerRecompile) duplicate();
        ast.sqlServerRecompile = start;
      } else if ((ast.function || dml) && eat("SCHEMABINDING")) {
        if (ast.sqlServerSchemaBinding || (dml && ast.sqlServerEncryption)) duplicate();
        ast.sqlServerSchemaBinding = start;
      } else if (dml && eat("NATIVE_COMPILATION")) {
        if (trigger->nativeCompilation || ast.sqlServerEncryption) duplicate();
        trigger->nativeCompilation = true;
      } else if (ast.function && (is("RETURNS") || is("CALLED"))) {
        if (ast.sqlServerReturnsNullOnNullInput) duplicate();
        ast.sqlServerReturnsNullOnNullInput = eat("RETURNS");
        if (*ast.sqlServerReturnsNullOnNullInput) {
          completionKeywords({"NULL ON NULL INPUT"});
          need("NULL");
        } else need("CALLED");
        completionKeywords({"ON NULL INPUT"});
        need("ON");
        completionKeywords({"NULL INPUT"});
        need("NULL");
        completionKeywords({"INPUT"});
        need("INPUT");
      } else if (eat("EXECUTE") || eat("EXEC")) {
        if (ast.sqlServerExecuteAs) duplicate();
        completionKeywords({"AS"});
        need("AS");
        if (ownerAllowed) completionKeywords({"CALLER", "SELF", "OWNER"});
        else completionKeywords({"CALLER", "SELF"});
        SqlServerModuleExecution execution;
        using Mode = SqlServerModuleExecution::Mode;
        if (eat("CALLER")) execution.mode = Mode::Caller;
        else if (eat("SELF")) execution.mode = Mode::Self;
        else if (ownerAllowed && eat("OWNER")) execution.mode = Mode::Owner;
        else if (token().kind == TokenKind::String) {
          const auto principal = take();
          if (principal.value.empty() || principal.value.find('\0') != std::string::npos)
            failAt(principal.range, "expected a non-empty SQL Server principal", DiagnosticCode::InvalidQueryShape);
          execution.mode = Mode::Principal;
          const char prefix = lexed.source.text()[principal.range.begin];
          execution.unicode = prefix == 'N' || prefix == 'n';
          execution.principal = principal.value;
        } else if (!ownerAllowed && is("OWNER")) {
          fail("EXECUTE AS OWNER is unavailable for database and server triggers", DiagnosticCode::InvalidQueryShape);
        } else fail("expected an execution context or a quoted SQL Server principal");
        execution.origin = {start.begin, tokens[at - 1].range.end};
        ast.sqlServerExecuteAs = std::move(execution);
      } else fail("expected a SQL Server module option");
    } while (eat(","));
    return true;
  }


void RoutineParser::sqlServerInlineBody() {
    completionKeywords({"WITH", "AS", "RETURN"});
    if (eat("WITH")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
      auto &binding = out.model.sqlServerSchemaBinding;
      auto &encryption = out.model.sqlServerEncryption;
      do {
        if (atCompletionSite()) {
          completionSite->keywords.clear();
          if (!binding) completionSite->keywords.emplace_back("SCHEMABINDING");
          if (!encryption) completionSite->keywords.emplace_back("ENCRYPTION");
        }
        if (!is("SCHEMABINDING") && !is("ENCRYPTION"))
          fail("expected SCHEMABINDING or ENCRYPTION for an inline table-valued function");
        auto &option = is("SCHEMABINDING") ? binding : encryption;
        if (option) fail("repeated inline function option");
        option = take().range;
      } while (eat(","));
      completionKeywords({"AS", "RETURN"});
    }
    if (eat("AS")) completionKeywords({"RETURN"});
    ProceduralAstNode body;
    body.kind = ProceduralKind::ReturnQuery;
    body.scope = scope;
    body.origin.begin = token().range.begin;
    need("RETURN");
    const bool wrapped = eat("(");
    if (atCompletionSite()) completionSite->returnQueryStart = true;
    if (!is("SELECT") && !is("WITH") && !atCompletionSite())
      fail("an inline table-valued function must return a SELECT query");
    body.expression = expressionUntil({";"});
    if (wrapped && !(completionSite && token().kind == TokenKind::End))
      need(")");
    body.origin.end = tokens[at - 1].range.end;
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::ReturnStatement, body.origin);
    out.model.rootBody = node(std::move(body));
  }


void RoutineParser::sqlServerTriggerDefinition() {
    auto &trigger = out.model.sqlServerTrigger.emplace();
    const auto relationName = [&] {
      const auto start = token().range.begin;
      std::vector<std::string> parts;
      do {
        if (parts.size() == 2)
          failAt({start, token().range.end}, "SQL Server trigger names accept only a schema qualifier",
                 DiagnosticCode::InvalidQueryShape);
        if (token().kind == TokenKind::Parameter)
          fail("a SQL Server trigger or its target cannot be a variable", DiagnosticCode::InvalidQueryShape);
        parts.push_back(name(false));
      } while (eat("."));
      return parts;
    };
    const auto nameBegin = token().range.begin;
    out.model.name = relationName();
    const SourceRange nameOrigin{nameBegin, tokens[at - 1].range.end};
    completionKeywords({"ON"});
    need("ON");
    completionKeywords({"DATABASE", "ALL SERVER"});
    if (atCompletionSite()) completionSite->triggerRelation = true;
    trigger.relationOrigin.begin = token().range.begin;
    if (eat("DATABASE")) {
      trigger.scope = SqlServerTriggerScope::Database;
    } else if (eat("ALL")) {
      completionKeywords({"SERVER"});
      need("SERVER");
      trigger.scope = SqlServerTriggerScope::Server;
    } else {
      trigger.relation = relationName();
    }
    trigger.relationOrigin.end = tokens[at - 1].range.end;
    const bool dml = trigger.scope == SqlServerTriggerScope::Relation;
    if (!dml && out.model.name.size() != 1)
      failAt(nameOrigin, "database and server triggers cannot have a schema qualifier", DiagnosticCode::InvalidQueryShape);
    const bool withOptions = sqlServerModuleOptions();
    const bool native = trigger.nativeCompilation || out.model.sqlServerSchemaBinding.has_value();
    if (native && (!trigger.nativeCompilation || !out.model.sqlServerSchemaBinding || !out.model.sqlServerExecuteAs))
      fail("native SQL Server triggers require NATIVE_COMPILATION, SCHEMABINDING and EXECUTE AS",
           DiagnosticCode::InvalidQueryShape);
    if (dml && !native) completionKeywords({"FOR", "AFTER", "INSTEAD OF"});
    else completionKeywords({"FOR", "AFTER"});
    if (!withOptions && atCompletionSite()) completionSite->keywords.emplace_back("WITH");
    trigger.forKeyword = eat("FOR");
    if (trigger.forKeyword || eat("AFTER")) trigger.timing = TriggerTiming::After;
    else if (dml && !native && eat("INSTEAD")) {
      completionKeywords({"OF"});
      need("OF");
      trigger.timing = TriggerTiming::InsteadOf;
    } else fail(dml && !native ? "expected FOR, AFTER, or INSTEAD OF in a SQL Server trigger" :
                                "expected FOR or AFTER in this SQL Server trigger");
    if (!dml) {
      std::set<std::string> seen;
      const bool server = trigger.scope == SqlServerTriggerScope::Server;
      do {
        if (server && seen.empty())
          completionKeywords({"LOGON", "DDL_SERVER_LEVEL_EVENTS", "CREATE_DATABASE", "ALTER_DATABASE",
                              "DROP_DATABASE", "CREATE_LOGIN", "ALTER_LOGIN", "DROP_LOGIN"});
        else if (server)
          completionKeywords({"DDL_SERVER_LEVEL_EVENTS", "CREATE_DATABASE", "ALTER_DATABASE", "DROP_DATABASE",
                              "CREATE_LOGIN", "ALTER_LOGIN", "DROP_LOGIN"});
        else
          completionKeywords({"DDL_DATABASE_LEVEL_EVENTS", "DDL_TABLE_EVENTS", "CREATE_TABLE", "ALTER_TABLE",
                              "DROP_TABLE", "CREATE_VIEW", "ALTER_VIEW", "DROP_VIEW"});
        if (token().kind != TokenKind::Word || is("AS") || is("NOT"))
          fail("expected a SQL Server trigger event or event group");
        const auto event = take();
        const auto name = asciiUpper(event.value);
        if (name == "LOGON" && (!server || !seen.empty() || is(",")))
          failAt(event.range, "LOGON must be the only event of an ALL SERVER trigger", DiagnosticCode::InvalidQueryShape);
        if (name == "INSERT" || name == "UPDATE" || name == "DELETE")
          failAt(event.range, "row events require a table or view trigger", DiagnosticCode::InvalidQueryShape);
        if (!seen.insert(name).second)
          failAt(event.range, "duplicate SQL Server trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.namedEvents.push_back({name, event.range});
      } while (eat(","));
    } else {
      do {
        completionKeywords({"INSERT", "UPDATE", "DELETE"});
        const auto origin = token().range;
        TriggerEvent event;
        if (eat("INSERT")) event = TriggerEvent::Insert;
        else if (eat("UPDATE")) event = TriggerEvent::Update;
        else if (eat("DELETE")) event = TriggerEvent::Delete;
        else fail("expected INSERT, UPDATE, or DELETE in a SQL Server DML trigger");
        if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
          failAt(origin, "duplicate SQL Server trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.events.push_back(event);
      } while (eat(","));
    }
    if (dml && !native) completionKeywords({"NOT FOR REPLICATION", "AS"});
    if (dml && !native && eat("NOT")) {
      completionKeywords({"FOR REPLICATION"});
      need("FOR");
      completionKeywords({"REPLICATION"});
      need("REPLICATION");
      trigger.notForReplication = true;
    }
    if (!dml || native || trigger.notForReplication) completionKeywords({"AS"});
    need("AS");
    enter();
    ProceduralAstNode root;
    root.kind = ProceduralKind::Block;
    root.scope = scope;
    root.origin.begin = token().range.begin;
    root.children = list({});
    if (root.children.empty() && !completionSite) fail("expected a SQL Server trigger body");
    root.origin.end = at ? tokens[at - 1].range.end : token().range.end;
    out.model.rootBody = node(std::move(root));
    eat(";");
    out.model.origin = {0, completionRecovery ? token().range.end : (at ? tokens[at - 1].range.end : 0)};
    leave();
  }


} // namespace quesail::sql::compiler::routine_detail
