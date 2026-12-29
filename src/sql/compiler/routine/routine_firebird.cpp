// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

void RoutineParser::firebirdDynamicCommand(ProceduralAstNode &n, bool loop) {
    completionKeywords({"STATEMENT"});
    need("STATEMENT");
    auto &command = n.firebirdDynamicSql.emplace();
    static const std::set<std::string> clauses{"WITH", "AS", "PASSWORD", "ROLE", "ON", "INTO", "DO", ";"};
    bool parameterized = false;
    if (is("(")) {
      if (completionSite && token(1).range.begin == completionSite->offset &&
          token(1).kind == TokenKind::String && (is(")", 2) || token(2).kind == TokenKind::End))
        completionSite->dynamicSqlLiteral = true;
      std::size_t parens = 1;
      for (std::size_t ahead = 1; token(ahead).kind != TokenKind::End && !is(";", ahead); ++ahead) {
        if ((ahead & 255u) == 0) checkStop(lexed);
        if (is("(", ahead)) ++parens;
        else if (is(")", ahead) && --parens == 0) {
          parameterized = is("(", ahead + 1);
          break;
        }
      }
    }
    const auto argument = [&](const std::set<std::string> &stops) {
      ProceduralAstNode value;
      value.kind = ProceduralKind::DynamicSqlArgument;
      value.scope = scope;
      value.origin = value.expression = expressionUntil(stops);
      return node(std::move(value));
    };
    if (parameterized) {
      need("(");
      n.expression = dynamicCommandExpression({")"});
      need(")");
      need("(");
      std::set<std::string> names;
      do {
        if (command.bindings.size() >= lexed.options.limits.columnsPerQuery)
          fail("Firebird EXECUTE STATEMENT argument count exceeds the limit", DiagnosticCode::ResourceLimit);
        FirebirdDynamicBinding binding;
        binding.excess = is("EXCESS") && !is(":=", 1) && eat("EXCESS");
        const bool named = binding.excess || is(":=", 1);
        if (!command.bindings.empty() && named != command.bindings.front().name.has_value())
          fail("Firebird EXECUTE STATEMENT cannot mix positional and named arguments", DiagnosticCode::InvalidQueryShape);
        if (named) {
          const auto origin = token().range;
          if (token().kind != TokenKind::Word)
            fail("Firebird dynamic parameter names must be unquoted identifiers");
          binding.name = name(false);
          if (!names.insert(*binding.name).second)
            failAt(origin, "Firebird dynamic parameter is assigned more than once", DiagnosticCode::InvalidQueryShape);
          need(":=");
        }
        binding.value = argument({",", ")"});
        command.bindings.push_back(std::move(binding));
      } while (eat(","));
      need(")");
    } else {
      n.expression = dynamicCommandExpression(clauses);
    }
    for (;;) {
      if (atCompletionSite()) {
        completionSite->keywords = {"WITH COMMON TRANSACTION", "WITH AUTONOMOUS TRANSACTION",
            "WITH CALLER PRIVILEGES", "AS USER", "PASSWORD", "ROLE", "ON EXTERNAL", "INTO"};
      }
      if (eat("WITH")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        if (eat("CALLER")) {
          need("PRIVILEGES");
          if (command.callerPrivileges) fail("duplicate WITH CALLER PRIVILEGES");
          command.callerPrivileges = true;
        } else {
          if (command.transaction != FirebirdDynamicTransaction::Default)
            fail("duplicate Firebird EXECUTE STATEMENT transaction option");
          command.transaction = eat("AUTONOMOUS") ? FirebirdDynamicTransaction::Autonomous
                                                  : FirebirdDynamicTransaction::Common;
          if (command.transaction == FirebirdDynamicTransaction::Common) need("COMMON");
          need("TRANSACTION");
        }
      } else if (eat("ON")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        need("EXTERNAL");
        if (eat("DATA")) need("SOURCE");
        if (command.dataSource) fail("duplicate ON EXTERNAL DATA SOURCE");
        command.dataSource = argument(clauses);
      } else if (eat("AS")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        need("USER");
        if (command.user) fail("duplicate AS USER");
        command.user = argument(clauses);
      } else if (eat("PASSWORD")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        if (command.password) fail("duplicate PASSWORD");
        command.password = argument(clauses);
      } else if (eat("ROLE")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        if (command.role) fail("duplicate ROLE");
        command.role = argument(clauses);
      } else {
        break;
      }
    }
    if (eat("INTO")) dynamicDestinationList(command.targets, "EXECUTE STATEMENT INTO");
    if (loop && command.targets.empty()) fail("FOR EXECUTE STATEMENT requires INTO targets");
  }


void RoutineParser::firebirdParameters(std::vector<ProceduralSymbolId> &parameters, bool output) {
    need("(");
    CstSpanGuard paramGuard(*this, cst::SyntaxKind::ParameterList, tokens[at - 1].range.begin);
    if (!out.model.anonymousBlock && !output && eat(")")) return;
    bool defaults = false;
    do {
      if (parameters.size() >= lexed.options.limits.columnsPerQuery)
        fail("Firebird parameter limit exceeded", DiagnosticCode::ResourceLimit);
      ProceduralSymbol parameter;
      parameter.kind = output ? SymbolKind::OutputParameter : SymbolKind::Parameter;
      parameter.mode = output ? ParameterMode::Out : ParameterMode::In;
      parameter.origin.begin = token().range.begin;
      parameter.name = name();
      firebirdDeclarationType(parameter, TypeUse::Signature);
      if (!output && out.model.anonymousBlock) {
        need("=");
        if (token().kind != TokenKind::Parameter || token().value != "?")
          fail("EXECUTE BLOCK input parameters require a ? marker");
        out.model.firebirdModule->inputMarkers.push_back(take().range);
      } else if (!output && (eat("DEFAULT") || eat("="))) {
        parameter.initializer = firebirdInitializer({",", ")"});
        defaults = true;
      } else if (!output && defaults) {
        fail("Firebird input parameters with defaults must be last", DiagnosticCode::InvalidQueryShape);
      }
      parameter.origin.end = token().range.begin;
      parameters.push_back(declare(std::move(parameter)));
      if (!output) {
        const auto &input = out.model.symbols[parameters.back()];
        std::uint32_t initializer = 0;
        if (input.initializer.end > input.initializer.begin) {
          ProceduralAstNode declaration;
          declaration.kind = ProceduralKind::FirebirdParameterDefault;
          declaration.scope = scope;
          declaration.target = input.id;
          declaration.origin = input.origin;
          declaration.expression = input.initializer;
          initializer = node(std::move(declaration));
        }
        out.model.firebirdModule->inputDefaults.push_back(initializer);
      }
    } while (eat(","));
    need(")");
  }


void RoutineParser::firebirdTriggerHeader(FirebirdTrigger &trigger) {
    const bool altering = out.model.action == RoutineDefinitionAction::Alter;
    const auto relation = [&] {
      if (atCompletionSite()) completionSite->triggerRelation = true;
      trigger.relationOrigin = token().range;
      trigger.relation = name(false);
    };
    const bool legacy = !altering && eat("FOR");
    if (legacy) relation();
    if (eat("ACTIVE")) trigger.active = true;
    else if (eat("INACTIVE")) trigger.active = false;
    if (atCompletionSite() && !altering) {
      auto &words = completionSite->keywords;
      words = {"BEFORE", "AFTER"};
      if (!legacy) words.emplace_back("ON");
      if (!trigger.active.has_value()) {
        if (!legacy) words.emplace_back("FOR");
        words.emplace_back("ACTIVE");
        words.emplace_back("INACTIVE");
      }
    }
    if (!altering && trigger.relation.empty() && eat("ON")) {
      using Event = FirebirdDatabaseEvent;
      completionKeywords({"CONNECT", "DISCONNECT", "TRANSACTION START", "TRANSACTION COMMIT", "TRANSACTION ROLLBACK"});
      if (eat("CONNECT")) trigger.databaseEvent = Event::Connect;
      else if (eat("DISCONNECT")) trigger.databaseEvent = Event::Disconnect;
      else {
        need("TRANSACTION");
        completionKeywords({"START", "COMMIT", "ROLLBACK"});
        if (eat("START")) trigger.databaseEvent = Event::TransactionStart;
        else if (eat("COMMIT")) trigger.databaseEvent = Event::TransactionCommit;
        else {
          need("ROLLBACK");
          trigger.databaseEvent = Event::TransactionRollback;
        }
      }
    } else if (!altering || is("BEFORE") || is("AFTER")) {
      if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
      else {
        need("AFTER");
        trigger.timing = TriggerTiming::After;
      }
      do {
        if (atCompletionSite()) {
          auto &words = completionSite->keywords;
          words.clear();
          const auto offer = [&](TriggerEvent event, const char *word) {
            if (std::find(trigger.events.begin(), trigger.events.end(), event) == trigger.events.end())
              words.emplace_back(word);
          };
          offer(TriggerEvent::Insert, "INSERT");
          offer(TriggerEvent::Update, "UPDATE");
          offer(TriggerEvent::Delete, "DELETE");
        }
        const auto origin = token().range;
        TriggerEvent event;
        if (eat("INSERT")) event = TriggerEvent::Insert;
        else if (eat("UPDATE")) event = TriggerEvent::Update;
        else if (eat("DELETE")) event = TriggerEvent::Delete;
        else fail("expected a Firebird DML trigger event", DiagnosticCode::UnsupportedSyntax);
        if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
          failAt(origin, "duplicate Firebird trigger event", DiagnosticCode::InvalidQueryShape);
        trigger.events.push_back(event);
      } while (eat("OR"));
      if (!altering && trigger.relation.empty()) {
        completionKeywords({"ON"});
        if (atCompletionSite() && trigger.events.size() < 3) completionSite->keywords.emplace_back("OR");
        need("ON");
        relation();
      }
    }
    if (eat("POSITION")) {
      const auto &number = token();
      unsigned position = 0;
      if (number.kind != TokenKind::Number) fail("Firebird trigger POSITION requires an unsigned integer");
      const auto end = number.value.data() + number.value.size();
      const auto parsed = std::from_chars(number.value.data(), end, position);
      if (parsed.ec != std::errc() || parsed.ptr != end || position > 32767)
        fail("Firebird trigger POSITION must be between 0 and 32767", DiagnosticCode::InvalidQueryShape);
      take();
      trigger.position = position;
    }
    if (atCompletionSite()) {
      auto &words = completionSite->keywords;
      words = {"SQL SECURITY", "AS"};
      if (altering) words.emplace_back("DROP SQL SECURITY");
      if (!trigger.position) {
        words.emplace_back("POSITION");
        if ((legacy || altering) && !trigger.events.empty() && trigger.events.size() < 3)
          words.emplace_back("OR");
        if (altering && !trigger.timing) {
          words.emplace_back("BEFORE");
          words.emplace_back("AFTER");
          if (!trigger.active.has_value()) {
            words.emplace_back("ACTIVE");
            words.emplace_back("INACTIVE");
          }
        }
      }
    }
    if (altering && eat("DROP")) {
      completionKeywords({"SQL SECURITY"});
      need("SQL");
      completionKeywords({"SECURITY"});
      need("SECURITY");
      trigger.dropSecurity = true;
    }
  }


void RoutineParser::firebirdRoutine() {
    const auto begin = token().range.begin;
    auto &module = out.model.firebirdModule.emplace();
    std::optional<CstSpanGuard> headerGuard;
    std::optional<CstSpanGuard> trigGuard;
    if (eat("EXECUTE")) {
      headerGuard.emplace(*this, cst::SyntaxKind::RoutineHeader, begin);
      need("BLOCK");
      out.model.anonymousBlock = true;
    } else {
      if (eat("ALTER")) {
        out.model.action = RoutineDefinitionAction::Alter;
      } else if (eat("RECREATE")) {
        out.model.action = RoutineDefinitionAction::Recreate;
      } else {
        need("CREATE");
        if (eat("OR")) {
          need("ALTER");
          out.model.action = RoutineDefinitionAction::CreateOrAlter;
        }
      }
      if (eat("FUNCTION")) out.model.function = true;
      else if (eat("TRIGGER")) module.trigger.emplace();
      else need("PROCEDURE");
      if (module.trigger) trigGuard.emplace(*this, cst::SyntaxKind::TriggerClause, begin);
      else headerGuard.emplace(*this, cst::SyntaxKind::RoutineHeader, begin);
      out.model.name = {name(false)};
    }
    enter();
    if (module.trigger) firebirdTriggerHeader(*module.trigger);
    else if (is("(")) firebirdParameters(out.model.parameters, false);
    if (out.model.function) {
      completionKeywords({"RETURNS"});
      need("RETURNS");
      ProceduralSymbol result;
      firebirdDeclarationType(result, TypeUse::Signature);
      if (result.firebirdNotNull) fail("Firebird function result types do not accept NOT NULL");
      out.model.result = std::move(result.type);
      module.resultCollation = std::move(result.firebirdCollation);
      out.model.deterministic = eat("DETERMINISTIC");
    } else if (!module.trigger && eat("RETURNS")) {
      firebirdParameters(module.outputs, true);
    }
    if (!out.model.anonymousBlock && !(module.trigger && module.trigger->dropSecurity) && eat("SQL")) {
      completionKeywords({"SECURITY"});
      need("SECURITY");
      completionKeywords({"DEFINER", "INVOKER"});
      if (eat("DEFINER")) module.securityDefiner = true;
      else {
        need("INVOKER");
        module.securityDefiner = false;
      }
    }
    // Preserve the alternatives recorded at the end of the trigger
    // header unless the optional security clause has been consumed.
    if (!module.trigger || module.securityDefiner.has_value() || module.trigger->dropSecurity)
      completionKeywords({"AS"});
    if (module.trigger && out.model.action == RoutineDefinitionAction::Alter && !is("AS")) {
      const auto &trigger = *module.trigger;
      if (!trigger.active && !trigger.timing && !trigger.position && !trigger.dropSecurity && !module.securityDefiner)
        fail("ALTER TRIGGER requires a header or body change");
    } else {
      need("AS");
      if (module.trigger && !module.trigger->databaseEvent) {
        auto &trigger = *module.trigger;
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Insert)
          trigger.oldRow = declareImplicit("OLD", "record", 0, true);
        if (trigger.events.size() != 1 || trigger.events.front() != TriggerEvent::Delete)
          trigger.newRow = declareImplicit("NEW", "record", 0, trigger.timing == TriggerTiming::After);
      }
      headerGuard.reset();
      out.model.rootBody = block(true);
    }
    eat(";");
    out.model.origin = {begin, tokens[at - 1].range.end};
    leave();
  }

RoutineParser::RoutineParser(Dialect d, std::string text, LanguageOptions opts, bool recovery,
                RoutineCompletionSite *site, const CatalogSnapshot *catalog,
                const NameResolutionContext *resolution)
    : lexed(d, std::move(text), std::move(opts), "<routine>"),
        completionRecovery(recovery), completionSite(site), catalog(catalog), resolution(resolution) {
    out.model.dialect = d;
    out.model.extension = lexed.options.extension;
    out.model.securityDefiner = dialectRoutineTraits(d).usesSecurityDefinerDefault;
    out.model.scopes.emplace_back();
    out.model.symbols.emplace_back();
    out.model.cursors.emplace_back();
    out.model.oracleRefCursorTypes.emplace_back();
    out.model.oracleRecordTypes.emplace_back();
    out.model.oracleCollectionTypes.emplace_back();
    out.model.oracleSubprograms.emplace_back();
    out.model.nodes.emplace_back();
    lex(lexed, true, true);
    for (const auto &t : lexed.tokens)
      if (t.kind != TokenKind::Comment)
        tokens.push_back(t);
  }


} // namespace quesail::sql::compiler::routine_detail
