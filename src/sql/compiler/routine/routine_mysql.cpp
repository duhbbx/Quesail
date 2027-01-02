// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

auto RoutineParser::eventSchedule() -> MySqlEventSchedule {
    CstSpanGuard schedGuard(*this, cst::SyntaxKind::DialectClause, token().range.begin);
    MySqlEventSchedule schedule;
    const std::set<std::string> endOfSchedule{"ON", "RENAME", "ENABLE", "DISABLE", "COMMENT", "DO", ";"};
    completionKeywords({"AT", "EVERY"});
    if (eat("AT")) {
      schedule.at = eventTime(endOfSchedule);
      return schedule;
    }
    need("EVERY");
    auto ends = endOfSchedule;
    ends.insert({"STARTS", "ENDS"});
    std::vector<std::string> units;
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (!supportedEventUnit(unit)) continue;
      units.emplace_back(intervalUnitName(unit));
    }
    ends.insert(units.begin(), units.end());
    if (completionSite) {
      // If a completed quantity precedes the replacement token, offer interval units.
      for (auto i = at + 1; i < tokens.size(); ++i) {
        if (ends.count(structuralSpelling(tokens[i])) || tokens[i].kind == TokenKind::End) break;
        if (tokens[i].range.begin != completionSite->offset) continue;
        const auto &previous = tokens[i - 1];
        if (previous.kind == TokenKind::Number || previous.kind == TokenKind::String ||
            structuralSpelling(previous) == ")") {
          completionSite->keywords = units;
        }
        break;
      }
    }
    schedule.every = eventTime(ends);
    const auto word = structuralSpelling(token());
    for (int i = 1; i <= static_cast<int>(IntervalUnit::MinuteSecond); ++i) {
      const auto unit = static_cast<IntervalUnit>(i);
      if (supportedEventUnit(unit) && word == intervalUnitName(unit)) {
        schedule.unit = unit;
        break;
      }
    }
    if (schedule.unit == IntervalUnit::None)
      fail("expected a supported event interval unit after EVERY quantity");
    take();
    if (eat("STARTS")) {
      auto beforeEnd = endOfSchedule;
      beforeEnd.insert("ENDS");
      schedule.starts = eventTime(beforeEnd);
    }
    if (eat("ENDS")) schedule.ends = eventTime(endOfSchedule);
    return schedule;
  }


void RoutineParser::mysqlEventDefinition(bool currentRole) {
    CstSpanGuard eventGuard(*this, cst::SyntaxKind::DialectStatement, tokens.empty() ? 0 : tokens[0].range.begin);
    auto &event = out.model.mysqlEvent.emplace();
    event.currentRole = currentRole;
    const bool alter = out.model.action == RoutineDefinitionAction::Alter;
    const bool replace = out.model.action == RoutineDefinitionAction::CreateOrReplace;
    if (replace && !dialectRoutineTraits(lexed.dialect).isMariaDbEngine)
      fail("MySQL CREATE EVENT does not support OR REPLACE", DiagnosticCode::UnsupportedSyntax);
    if (!alter && !replace) {
      completionKeywords({"IF NOT EXISTS"});
      if (is("IF")) routineIfNotExists();
    }
    out.model.name = qualified();
    if (out.model.name.size() > 2)
      fail("an event name accepts at most a database qualifier");
    enter();
    completionKeywords(alter ? std::initializer_list<const char *>{
        "ON SCHEDULE", "ON COMPLETION", "RENAME TO", "ENABLE", "DISABLE", "COMMENT", "DO"}
        : std::initializer_list<const char *>{"ON SCHEDULE"});
    if (!alter || (is("ON") && is("SCHEDULE", 1))) {
      need("ON");
      completionKeywords({"SCHEDULE"});
      need("SCHEDULE");
      event.schedule = eventSchedule();
    }
    if (is("ON") && is("COMPLETION", 1)) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, token().range.begin);
      take();
      take();
      completionKeywords({"PRESERVE", "NOT PRESERVE"});
      event.preserve = !eat("NOT");
      completionKeywords({"PRESERVE"});
      need("PRESERVE");
    }
    if (alter && eat("RENAME")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
      completionKeywords({"TO"});
      need("TO");
      event.renameTo = qualified();
      if (event.renameTo.size() > 2) fail("an event name accepts at most a database qualifier");
    }
    if (eat("ENABLE")) {
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, tokens[at - 1].range);
      event.status = MySqlEventStatus::Enabled;
    } else if (eat("DISABLE")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
      event.status = MySqlEventStatus::Disabled;
      if (eat("ON")) {
        if (dialectRoutineTraits(lexed.dialect).supportsMySqlReplicaKeyword) completionKeywords({"REPLICA", "SLAVE"});
        else completionKeywords({"SLAVE"});
        if (dialectRoutineTraits(lexed.dialect).supportsMySqlReplicaKeyword && eat("REPLICA"))
          event.status = MySqlEventStatus::DisabledOnReplica;
        else {
          need("SLAVE");
          event.status = MySqlEventStatus::DisabledOnSlave;
        }
      }
    }
    if (eat("COMMENT")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
      if (token().kind != TokenKind::String) fail("expected a quoted event comment");
      out.model.comment = take().value;
    }
    if (!alter || is("DO")) {
      completionKeywords({"DO"});
      need("DO");
      if (atCompletionSite()) completionSite->statement = true;
      event.compoundBody = is("BEGIN") || mysqlBlockLabelAhead();
      if (event.compoundBody) {
        out.model.rootBody = block();
      } else {
        ProceduralAstNode body;
        body.kind = ProceduralKind::Block;
        body.scope = scope;
        body.origin.begin = token().range.begin;
        body.children.push_back(statement(true));
        body.origin.end = tokens[at - 1].range.end;
        out.model.rootBody = node(std::move(body));
      }
    }
    if (alter && !event.schedule && !event.preserve && !event.status &&
        event.renameTo.empty() && !out.model.comment && !out.model.rootBody)
      fail("ALTER EVENT requires at least one event attribute");
    // With no DO clause there must still be a statement boundary.
    if ((!out.model.rootBody || event.compoundBody) && !eat(";") && token().kind != TokenKind::End)
      fail("expected the end of the event definition");
    out.model.origin = {0, tokens[at - 1].range.end};
    leave();
  }


void RoutineParser::mySqlTriggerDefinition(bool currentRole) {
    if (out.model.action != RoutineDefinitionAction::Create &&
        !(dialectRoutineTraits(lexed.dialect).isMariaDbEngine && out.model.action == RoutineDefinitionAction::CreateOrReplace))
      fail("trigger definitions require CREATE TRIGGER", DiagnosticCode::InvalidQueryShape);
    if (!typeParser) typeParser = createParser(lexed);
    NameCompletionProbe probe{completionSite ? completionSite->offset : std::string::npos};
    if (completionSite) typeParser->setNameCompletionProbe(&probe);
    const auto collectCompletion = [&] {
      typeParser->setNameCompletionProbe(nullptr);
      if (!completionSite) return;
      completionSite->triggerRelation = probe.kind == NameCompletionKind::Table;
      if (!probe.keywords.empty()) completionSite->keywords = std::move(probe.keywords);
    };
    ModelTrigger syntax;
    std::size_t bodyAt = 0;
    const auto diagnosticStart = lexed.diagnostics.size();
    try {
      std::tie(syntax, bodyAt) = typeParser->parseMySqlTriggerHeaderAt(token().range.begin);
    } catch (const ParseFailure &) {
      collectCompletion();
      for (auto i = diagnosticStart; i < lexed.diagnostics.size(); ++i)
        recordDiagnostic(out, lexed.options.limits.diagnostics, lexed.diagnostics[i]);
      throw Failure{};
    }
    collectCompletion();
    if (out.model.action == RoutineDefinitionAction::CreateOrReplace && syntax.ifGuard)
      failAt(token().range, "OR REPLACE and IF NOT EXISTS cannot be combined",
             DiagnosticCode::InvalidQueryShape);
    while (token().range.begin < bodyAt) take();
    auto &trigger = out.model.mySqlTrigger.emplace();
    trigger.currentRole = currentRole;
    auto &header = trigger.header;
    header.name = std::move(syntax.name);
    header.target = std::move(syntax.target);
    header.updateColumns = std::move(syntax.updateColumns);
    if (completionSite && probe.mariaDbTriggerUpdateColumn)
      completionSite->mariaDbTriggerUpdateColumnTable = header.target;
    header.targetOrigin = syntax.targetOrigin;
    header.event = syntax.event;
    header.additionalEvents = std::move(syntax.additionalEvents);
    header.timing = syntax.timing;
    header.explicitRow = syntax.explicitRow;
    header.ifGuard = syntax.ifGuard;
    header.order = syntax.order;
    header.relativeTrigger = std::move(syntax.relativeTrigger);
    out.model.name = header.name;
    enter();
    const auto events = header.eventMask();
    if (events & (triggerEventBit(TriggerEvent::Update) | triggerEventBit(TriggerEvent::Delete)))
      trigger.oldRow = declareImplicit("old", "record", 0, true);
    if (events & (triggerEventBit(TriggerEvent::Insert) | triggerEventBit(TriggerEvent::Update)))
      trigger.newRow = declareImplicit("new", "record", 0, header.timing != TriggerTiming::Before ||
          (events & triggerEventBit(TriggerEvent::Delete)));
    header.compound = is("BEGIN") || mysqlBlockLabelAhead();
    if (header.compound) {
      out.model.rootBody = block();
      eat(";");
    } else {
      ProceduralAstNode body;
      body.kind = ProceduralKind::Block;
      body.scope = scope;
      body.origin.begin = token().range.begin;
      if (atCompletionSite()) completionSite->statement = true;
      body.children.push_back(statement(true));
      body.origin.end = tokens[at - 1].range.end;
      out.model.rootBody = node(std::move(body));
    }
    out.model.origin = {tokens.front().range.begin, tokens[at - 1].range.end};
    leave();
  }


void RoutineParser::consumeMySqlTypeAttributes(SourceRange &origin) {
  if (!mysql(lexed.dialect)) return;
  auto attrName = [&] {
    if (token().kind == TokenKind::String) { take(); return; }
    (void)name(false);
  };
  for (;;) {
    if (eat("CHARACTER")) {
      need("SET");
      attrName();
    } else if (eat("CHARSET")) {
      attrName();
    } else if (eat("COLLATE")) {
      attrName();
    } else if (eat("BINARY") || eat("ASCII") || eat("UNICODE")) {
    } else {
      break;
    }
    origin.end = tokens[at - 1].range.end;
  }
}

} // namespace quesail::sql::compiler::routine_detail
