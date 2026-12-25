// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

bool tryParseOracleResultCacheAttribute(const std::vector<Token> &, std::size_t &, std::optional<Diagnostic> &, bool &);

auto RoutineParser::oracleIndexedFieldWrite(ProceduralAstNode &n) -> bool {
    if (!dialectRoutineTraits(lexed.dialect).isOracleEngine || (lexed.options.extension != SqlExtension::None && lexed.options.extension != SqlExtension::Dameng)) return false;
    const auto isName = [&](std::size_t i) {
      return token(i).kind == TokenKind::Word || token(i).kind == TokenKind::Identifier;
    };
    if (!isName(0)) return false;
    std::size_t next = 1;
    while (is(".", next) && isName(next + 1)) {
      if ((next & 255u) == 1) checkStop(lexed);
      next += 2;
    }
    if (!is("(", next)) return false;
    bool complex = next > 3;
    std::size_t depth = 0;
    for (; token(next).kind != TokenKind::End; ++next) {
      if ((next & 255u) == 0) checkStop(lexed);
      if (is(";", next)) return false;
      if (!depth && is(":=", next)) break;
      if (is("(", next)) {
        ++depth;
      } else if (is(")", next)) {
        if (!depth) return false;
        if (--depth == 0 && (is(".", next + 1) || is("(", next + 1))) complex = true;
      }
    }
    if (!complex && is(".", 1)) {
      const auto &name = token();
      const auto local = find(canonicalIdentifier(lexed.dialect, name.value, name.kind == TokenKind::Identifier));
      complex = local && out.model.symbols.at(local).record;
    }
    if (!complex || !is(":=", next)) return false;
    CstSpanGuard assignGuard(*this, cst::SyntaxKind::AssignStatement, token().range.begin);
    ProceduralAstNode destination;
    destination.kind = ProceduralKind::OracleAssignmentTarget;
    destination.scope = scope;
    destination.origin = destination.expression = expressionUntil({":=", ";"});
    need(":=");
    n.kind = ProceduralKind::Assign;
    n.oracleAssignmentTarget = node(std::move(destination));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }


auto RoutineParser::oracleCollectionWrite(ProceduralAstNode &n) -> bool {
    if (!dialectRoutineTraits(lexed.dialect).isOracleEngine || (lexed.options.extension != SqlExtension::None && lexed.options.extension != SqlExtension::Dameng)) return false;
    const auto isName = [&](std::size_t index) {
      return token(index).kind == TokenKind::Word || token(index).kind == TokenKind::Identifier;
    };
    const bool qualified = is(".", 1) && isName(2);
    if (!isName(0) || !is("(", qualified ? 3 : 1)) return false;
    const auto spelling = [&](std::size_t index) {
      const auto &part = token(index);
      return canonicalIdentifier(lexed.dialect, part.value, part.kind == TokenKind::Identifier);
    };
    const auto id = qualified ? qualifiedLocal(spelling(0), spelling(2)) : find(spelling(0));
    if (!id) return false;
    const auto &target = out.model.symbols.at(id);
    const auto *declared = &target;
    while (!declared->oracleCollectionType && declared->typeSource && declared->typeSourceFields.empty())
      declared = &out.model.symbols.at(declared->typeSource);
    if (!declared->oracleCollectionType && !oracleSystemCollection(declared->type.name)) return false;
    const auto destination = token().range;
    CstSpanGuard assignGuard(*this, cst::SyntaxKind::AssignStatement, destination.begin);
    take();
    if (qualified) {
      need(".");
      take();
    }
    need("(");
    ProceduralAstNode index;
    index.kind = ProceduralKind::OracleCollectionIndex;
    index.scope = scope;
    index.target = id;
    index.origin = index.expression = expressionUntil({",", ")"});
    if (is(",")) fail("a collection subscript requires one index", DiagnosticCode::InvalidQueryShape);
    need(")");
    need(":=");
    if (!routineSymbolWritable({lexed.dialect, lexed.options.extension}, target))
      failAt(destination, "assignment cannot write to a read-only collection", DiagnosticCode::InvalidQueryShape);
    n.kind = ProceduralKind::Assign;
    n.target = id;
    n.oracleCollectionIndex = node(std::move(index));
    n.expression = statementExpression(true);
    statementEnd(true);
    return true;
  }


auto RoutineParser::damengParameterMode(bool inputOnly) -> ParameterMode {
    if (atCompletionSite()) {
      if (inputOnly) completionSite->damengParameterModes = {"IN"};
      else completionSite->damengParameterModes = {"IN", "OUT", "IN OUT", "OUT IN"};
    }
    if (eat("IN")) {
      if (!inputOnly && atCompletionSite()) completionSite->damengParameterModes = {"OUT"};
      return eat("OUT") ? ParameterMode::InOut : ParameterMode::In;
    }
    if (eat("OUT")) {
      if (!inputOnly && atCompletionSite()) completionSite->damengParameterModes = {"IN"};
      return eat("IN") ? ParameterMode::InOut : ParameterMode::Out;
    }
    return ParameterMode::In;
  }


void RoutineParser::oracleDynamicCommand(ProceduralAstNode &n, bool openCursor, bool bulk) {
    using Destination = OracleDynamicDestination;
    using Words = std::initializer_list<const char *>;
    n.expression = dynamicCommandExpression({"INTO", "BULK", "USING", "RETURN", "RETURNING", ";"},
        openCursor ? Words{"USING"} : Words{"INTO", "BULK COLLECT INTO", "USING", "RETURNING"});
    auto &command = n.oracleDynamicSql.emplace();
    const auto directSubscript = [&](std::size_t begin) {
      // Parentheses around the array input or around its index stop Oracle
      // from treating it as a native bulk bind.
      const auto qualifiedNameAt = [&](std::size_t &i) {
        while (i < at && (tokens[i].kind == TokenKind::Word || tokens[i].kind == TokenKind::Identifier)) {
          ++i;
          if (i == at || structuralSpelling(tokens[i]) != ".") return true;
          ++i;
        }
        return false;
      };
      if (!qualifiedNameAt(begin)) return false;
      bool direct = false;
      while (begin < at && structuralSpelling(tokens[begin]) == "(") {
        const auto first = ++begin;
        std::size_t depth = 1;
        for (; begin < at; ++begin) {
          if ((begin & 255u) == 0) checkStop(lexed);
          const auto word = structuralSpelling(tokens[begin]);
          if (word == "(") ++depth;
          if (word == ")" && !--depth) break;
        }
        if (begin == at) return false;
        auto index = first;
        direct = qualifiedNameAt(index) && index == begin;
        ++begin;
        if (begin < at && structuralSpelling(tokens[begin]) == ".") {
          ++begin;
          if (!qualifiedNameAt(begin)) return false;
        }
      }
      return direct && begin == at;
    };
    const auto into = [&](bool returning) {
      const bool collect = eat("BULK");
      if (collect) {
        completionKeywords({"COLLECT"});
        need("COLLECT");
      }
      completionKeywords({"INTO"});
      need("INTO");
      command.destination = returning ? (collect ? Destination::ReturningBulk : Destination::Returning)
                                      : (collect ? Destination::SelectBulk : Destination::Select);
      dynamicDestinationList(command.targets, returning ? "RETURNING INTO" : "EXECUTE IMMEDIATE INTO", collect);
    };
    if (!openCursor && (is("INTO") || is("BULK"))) into(false);
    if (eat("USING")) {
      do {
        if (command.binds.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE IMMEDIATE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        OracleDynamicBind bind;
        bind.origin.begin = token().range.begin;
        if (dameng()) {
          bind.mode = damengParameterMode(openCursor);
        } else if (eat("IN")) {
          if (eat("OUT")) bind.mode = ParameterMode::InOut;
        } else if (eat("OUT")) {
          bind.mode = ParameterMode::Out;
        }
        if (openCursor && bind.mode != ParameterMode::In)
          failAt({bind.origin.begin, tokens[at - 1].range.end},
                 n.oracleCursorIteration ? "a dynamic Oracle iterator requires input-only bind variables" :
                                           "OPEN FOR SELECT requires input-only bind variables",
                 DiagnosticCode::InvalidQueryShape);
        if (bind.mode == ParameterMode::In || out.model.edbSpl) {
          const auto argument = at;
          ProceduralAstNode value;
          value.kind = ProceduralKind::DynamicSqlArgument;
          value.scope = scope;
          value.origin = value.expression = expressionUntil({",", "RETURN", "RETURNING", ";"}, false,
              openCursor ? Words{} : bulk ? Words{"RETURNING BULK COLLECT INTO", "RETURNING INTO"}
                                          : Words{"RETURNING", "RETURNING BULK COLLECT INTO"});
          if (argument == at) fail("USING requires a bind argument");
          if (!out.model.edbSpl && at == argument + 1 && structuralSpelling(tokens[argument]) == "NULL")
            failAt(value.origin, "USING NULL requires a typed variable or expression", DiagnosticCode::InvalidQueryShape);
          if (bulk) bind.directSubscriptSyntax = directSubscript(argument);
          bind.value = node(std::move(value));
        } else {
          bind.value = dynamicDestination("EXECUTE IMMEDIATE USING");
        }
        bind.origin.end = tokens[at - 1].range.end;
        command.binds.push_back(std::move(bind));
      } while (eat(","));
    }
    if (!openCursor && !out.model.edbSpl && (eat("RETURN") || eat("RETURNING"))) {
      completionKeywords({"INTO", "BULK COLLECT INTO"});
      if (command.destination != Destination::None)
        fail("EXECUTE IMMEDIATE cannot combine SELECT INTO and RETURNING INTO", DiagnosticCode::InvalidQueryShape);
      const auto outputBind = std::find_if(command.binds.begin(), command.binds.end(),
          [](const auto &bind) { return bind.mode != ParameterMode::In; });
      if (outputBind != command.binds.end())
        failAt(outputBind->origin, "RETURNING INTO requires input-only USING arguments", DiagnosticCode::InvalidQueryShape);
      into(true);
    }
  }


auto RoutineParser::oracleSqlMacro(const Token &attribute) -> OracleSqlMacro {
    const auto checkVersion = [&](SqlFeature feature, SourceRange where,
                                  const char *requirement) {
      const auto status = featureStatus(lexed.dialect, lexed.options, feature);
      if (status == FeatureStatus::RequiresNewerVersion)
        failAt(where, requirement, DiagnosticCode::UnsupportedVersion);
      if (status == FeatureStatus::Unavailable)
        failAt(where, "SQL_MACRO is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
    };
    checkVersion(SqlFeature::OracleTableMacro, attribute.range, "SQL_MACRO requires Oracle 19.7 or later");
    OracleSqlMacro macro;
    macro.origin = attribute.range;
    if (is("(")) {
      checkVersion(SqlFeature::OracleExplicitMacroKind, token().range,
                   "explicit SQL_MACRO kind requires Oracle 21c or later");
      take();
      completionKeywords({"TABLE", "SCALAR", "TYPE =>"});
      if (eat("TYPE")) {
        need("=>");
        completionKeywords({"TABLE", "SCALAR"});
      }
      if (eat("SCALAR"))
        macro.kind = OracleSqlMacroKind::Scalar;
      else
        need("TABLE");
      need(")");
      macro.explicitKind = true;
      macro.origin.end = tokens[at - 1].range.end;
    }
    return macro;
  }

// Inline table-valued functions have a narrower option set and no execution context.

void RoutineParser::edbPackageOptions(EdbPackageOptions &options) {
    static const std::set<std::string> optionEnds{
        ";", "AS", "IS", "STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET"};
    std::set<std::vector<std::string>> settingNames;
    const auto duplicate = [&](bool present, std::string_view option) {
      if (present) fail("duplicate EDB package member option: " + std::string(option));
    };
    while (token().kind != TokenKind::End) {
      completionKeywords({"STRICT", "LEAKPROOF", "PARALLEL", "COST", "ROWS", "SET", "AS", "IS"});
      if (is("STRICT") || is("LEAKPROOF")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, token().range.begin);
        const auto name = structuralSpelling(take());
        auto &value = name == "STRICT" ? options.strict : options.leakproof;
        duplicate(value, name);
        value = true;
      } else if (eat("PARALLEL")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        duplicate(options.parallel.has_value(), "PARALLEL");
        completionKeywords({"UNSAFE", "RESTRICTED", "SAFE"});
        if (eat("UNSAFE")) options.parallel = EdbPackageParallelism::Unsafe;
        else if (eat("RESTRICTED")) options.parallel = EdbPackageParallelism::Restricted;
        else {
          need("SAFE");
          options.parallel = EdbPackageParallelism::Safe;
        }
      } else if (is("COST") || is("ROWS")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, token().range.begin);
        const auto name = structuralSpelling(take());
        auto &bound = name == "COST" ? options.cost : options.rows;
        duplicate(bound.has_value(), name);
        if (token().kind != TokenKind::Number) fail("EDB package member " + name + " requires a positive number");
        const auto number = take();
        char *end = nullptr;
        const auto value = std::strtod(number.value.c_str(), &end);
        if (*end || !std::isfinite(value) || value <= 0)
          failAt(number.range, "EDB package member " + name + " requires a positive number",
                 DiagnosticCode::InvalidQueryShape);
        bound = number.range;
      } else if (eat("SET")) {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        EdbPackageSetting setting;
        setting.origin.begin = tokens[at - 1].range.begin;
        setting.name = qualified();
        if (!settingNames.insert(setting.name).second)
          fail("duplicate configuration parameter in EDB package member SET");
        if (eat("FROM")) need("CURRENT");
        else {
          if (!eat("TO")) need("=");
          setting.value = expressionUntil(optionEnds);
          if (setting.value->begin == setting.value->end) fail("EDB package member SET requires a value");
        }
        setting.origin.end = tokens[at - 1].range.end;
        options.settings.push_back(std::move(setting));
      } else {
        break;
      }
    }
  }


void RoutineParser::oraclePackageBody() {
    CstSpanGuard pkgBodyGuard(*this, cst::SyntaxKind::PackageBody, tokens.empty() ? 0 : tokens[0].range.begin);
    auto &package = out.model.oraclePackageBody.emplace();
    const bool edition = !edbProfile();
    if (edition && eat("EDITIONABLE")) package.edition = PackageEdition::Editionable;
    else if (edition && eat("NONEDITIONABLE")) package.edition = PackageEdition::NonEditionable;
    need("PACKAGE");
    need("BODY");
    if (mariaOracle() && eat("IF")) {
      need("NOT");
      need("EXISTS");
    }
    if (completionSite) {
      for (std::size_t i = 0; i < 2; ++i) {
        if (token(i * 2).range.begin == completionSite->offset)
          completionSite->oraclePackageName = true;
        if (!is(".", i * 2 + 1)) break;
      }
    }
    out.model.name = qualified();
    if (out.model.name.size() > 2)
      fail("package names support a single schema qualifier");
    if (!eat("AS")) need("IS");
    package.scope = enter();
    out.model.scopes.at(scope).label = out.model.name.back();
    if ((out.model.edbSpl || dialectRoutineTraits(lexed.dialect).isOracleEngine) && catalog && resolution) {
      const auto source = tokens[at - 1].range.end;
      importEdbPackageTypes(out.model.name, {source, source}, true);
      const auto variables = catalog->findEdbPackageVariables(*resolution, out.model.name);
      for (const auto &entry : variables) {
        checkStop(lexed);
        ProceduralSymbol symbol;
        symbol.name = entry.name;
        symbol.type = entry.type;
        symbol.constant = entry.constant;
        symbol.edbPackagePublic = out.model.edbSpl;
        symbol.origin = symbol.type.origin = {source, source};
        resolveOracleVariableType(symbol);
        declare(std::move(symbol));
      }
    }
    ProceduralAstNode root;
    root.kind = ProceduralKind::Block;
    root.scope = scope;
    root.origin.begin = token().range.begin;
    while (!is("BEGIN") && !is("END") && token().kind != TokenKind::End) {
      const auto first = token().range;
      if (is("FUNCTION") || is("PROCEDURE")) {
        auto &element = package.declarations.emplace_back(OraclePackageMember{});
        auto &member = std::get<OraclePackageMember>(element);
        member.origin.begin = first.begin;
        member.function = eat("FUNCTION");
        if (!member.function) need("PROCEDURE");
        member.name = name(false);
        member.scope = enter();
        out.model.scopes.at(scope).label = member.name;
        parameters(member.parameters);
        if (out.model.edbSpl)
          for (const auto id : member.parameters)
            out.model.symbols.at(id).constant = out.model.symbols.at(id).mode == ParameterMode::In;
        if (member.function) {
          need("RETURN");
          member.result = type(member.resultTypeSource, TypeUse::Signature);
          const bool deterministic = eat("DETERMINISTIC");
          if (out.model.edbSpl) member.edbOptions.emplace().deterministic = deterministic;
          if (!out.model.edbSpl && atCompletionSite() && !deterministic &&
              featureStatus(lexed.dialect, lexed.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            completionKeywords({"AS", "IS", "SQL_MACRO"});
          const auto &attribute = token();
          if (!out.model.edbSpl && eat("SQL_MACRO")) {
            if (deterministic)
              failAt(attribute.range, "SQL_MACRO cannot be combined with DETERMINISTIC", DiagnosticCode::InvalidQueryShape);
            member.oracleSqlMacro = oracleSqlMacro(attribute);
          }
        }
        if (!out.model.edbSpl) { bool rcWritten = false; const auto rcStart = token().range.begin; std::optional<Diagnostic> rcErr; if (tryParseOracleResultCacheAttribute(tokens, at, rcErr, rcWritten)) { if (rcErr) failAt(rcErr->range, rcErr->message, rcErr->code); if (member.oracleSqlMacro) failAt(tokens[at - 1].range, "SQL_MACRO cannot be combined with RESULT_CACHE", DiagnosticCode::InvalidQueryShape); if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {rcStart, tokens[at - 1].range.end}); } }
        if (out.model.edbSpl) {
          if (!member.edbOptions) member.edbOptions.emplace();
          edbPackageOptions(*member.edbOptions);
        }
        member.header = {first.begin, tokens[at - 1].range.end};
        member.heading = std::string(lexed.source.slice(member.header));
        if (cstRecorder_ && member.header.end > member.header.begin) cstRecorder_->recordSpan(cst::SyntaxKind::RoutineHeader, member.header);
        if (!is(";")) {
          if (!eat("AS")) need("IS");
          member.body = oracleSubprogramBody(member.function, member.name);
        }
        need(";");
        member.origin.end = tokens[at - 1].range.end;
        leave();
      } else {
        if (is("CURSOR")) pendingDeclarations.push_back(oracleCursorDeclaration());
        else if (is("TYPE")) pendingDeclarations.push_back(oracleTypeDeclaration());
        else variableDeclaration(false);
        for (auto id : pendingDeclarations) package.declarations.emplace_back(id);
        pendingDeclarations.clear();
      }
      if (package.declarations.size() >= lexed.options.limits.nodes)
        fail("package declaration limit exceeded", DiagnosticCode::ResourceLimit);
    }
    if (is("BEGIN"))
      package.initialization = block(false, out.model.name.back());
    else {
      need("END");
      if (!is(";") && name(false) != out.model.name.back())
        failAt(tokens[at - 1].range, "package end name does not match its declaration",
               DiagnosticCode::InvalidQueryShape);
    }
    need(";");
    root.origin.end = tokens[at - 1].range.end;
    out.model.rootBody = node(std::move(root));
    out.model.origin = {0, tokens[at - 1].range.end};
    leave();
  }


void RoutineParser::damengTriggerDefinition() {
    auto &trigger = out.model.damengTrigger.emplace();
    const bool damengProfile = dameng();
    const auto relationName = [&] {
      const auto start = token().range.begin;
      auto parts = qualified();
      if (parts.size() > 2)
        failAt({start, tokens[at - 1].range.end},
               damengProfile ? "Dameng trigger names accept only a schema qualifier"
                             : "Oracle trigger names accept only a schema qualifier",
               DiagnosticCode::InvalidQueryShape);
      return parts;
    };
    out.model.name = relationName();
    if (damengProfile) damengEncryption();
    completionKeywords({"BEFORE", "AFTER", "INSTEAD OF"});
    if (eat("BEFORE")) trigger.timing = TriggerTiming::Before;
    else if (eat("AFTER")) trigger.timing = TriggerTiming::After;
    else if (eat("INSTEAD")) {
      need("OF");
      trigger.timing = TriggerTiming::InsteadOf;
    } else fail(damengProfile ? "expected BEFORE, AFTER, or INSTEAD OF in a Dameng DML trigger"
                              : "expected BEFORE, AFTER, or INSTEAD OF in an Oracle DML trigger");
    do {
      completionKeywords({"INSERT", "UPDATE", "DELETE"});
      const auto origin = token().range;
      TriggerEvent event;
      if (eat("INSERT")) event = TriggerEvent::Insert;
      else if (eat("UPDATE")) event = TriggerEvent::Update;
      else if (eat("DELETE")) event = TriggerEvent::Delete;
      else fail("expected INSERT, UPDATE, or DELETE in a trigger");
      if (std::find(trigger.events.begin(), trigger.events.end(), event) != trigger.events.end())
        failAt(origin, "duplicate trigger event", DiagnosticCode::InvalidQueryShape);
      trigger.events.push_back(event);
      if (event == TriggerEvent::Update && eat("OF")) {
        if (trigger.timing == TriggerTiming::InsteadOf)
          failAt(origin, "INSTEAD OF triggers do not accept UPDATE OF", DiagnosticCode::InvalidQueryShape);
        std::set<std::string> unique;
        do {
          if (trigger.updateColumns.size() >= std::min<std::size_t>(128, lexed.options.limits.columnsPerQuery))
            fail("trigger UPDATE OF column limit exceeded", DiagnosticCode::ResourceLimit);
          const auto field = token().range;
          auto column = name(false);
          if (!unique.insert(column).second)
            failAt(field, "duplicate trigger column", DiagnosticCode::DuplicateAlias);
          trigger.updateColumns.push_back({std::move(column), field});
        } while (eat(","));
      }
      completionKeywords({"OR", "ON"});
    } while (eat("OR"));
    if (damengProfile && is("LOCAL"))
      fail("LOCAL triggers require Dameng MPP execution semantics", DiagnosticCode::UnsupportedSyntax);
    need("ON");
    if (atCompletionSite()) completionSite->triggerRelation = true;
    trigger.relationOrigin.begin = token().range.begin;
    trigger.relation = relationName();
    trigger.relationOrigin.end = tokens[at - 1].range.end;
    if (eat("REFERENCING")) {
      const auto alias = [&] {
        eat("ROW");
        eat("AS");
        if (token().kind != TokenKind::Word)
          fail("expected an unquoted trigger row alias");
        return name(false);
      };
      if (eat("OLD")) {
        trigger.oldAlias = alias();
        if (eat("NEW")) trigger.newAlias = alias();
      } else {
        need("NEW");
        trigger.newAlias = alias();
        if (eat("OLD")) trigger.oldAlias = alias();
      }
    }
    completionKeywords({"FOR EACH ROW", "FOR EACH STATEMENT", "DECLARE", "BEGIN"});
    if (eat("FOR")) {
      need("EACH");
      completionKeywords({"ROW", "STATEMENT"});
      trigger.eachRow = eat("ROW");
      if (!*trigger.eachRow) need("STATEMENT");
    }
    if (trigger.timing == TriggerTiming::InsteadOf && trigger.eachRow == false)
      fail("INSTEAD OF triggers must be row level", DiagnosticCode::InvalidQueryShape);
    if ((trigger.oldAlias || trigger.newAlias) && !trigger.rowLevel())
      fail("REFERENCING requires a row-level trigger", DiagnosticCode::InvalidQueryShape);
    enter();
    if (trigger.rowLevel()) {
      const auto oldName = trigger.oldAlias.value_or("OLD");
      const auto newName = trigger.newAlias.value_or("NEW");
      if (oldName == newName)
        fail("OLD and NEW trigger aliases must be distinct", DiagnosticCode::DuplicateAlias);
      const bool onlyDelete = trigger.events.size() == 1 && trigger.events.front() == TriggerEvent::Delete;
      trigger.oldRow = declareImplicit(":" + oldName, "record", 0, true);
      trigger.newRow = declareImplicit(":" + newName, "record", 0, trigger.timing != TriggerTiming::Before || onlyDelete);
    }
    if (!damengProfile) {
      while (true) {
        if (eat("ENABLE") || eat("DISABLE")) continue;
        if (eat("FOLLOWS") || eat("PRECEDES")) {
          do {
            qualified();
          } while (eat(","));
          continue;
        }
        break;
      }
    } else if (is("FOLLOWS") || is("PRECEDES")) {
      fail("Dameng trigger ordering requires an ordering dependency model", DiagnosticCode::UnsupportedSyntax);
    }
    if (trigger.rowLevel()) completionKeywords({"WHEN", "DECLARE", "BEGIN"});
    if (is("WHEN")) {
      const auto start = take().range.begin;
      if (!trigger.rowLevel())
        fail("WHEN requires a row-level trigger", DiagnosticCode::InvalidQueryShape);
      need("(");
      const auto conditionStart = tokens[at - 1].range.end;
      ProceduralAstNode condition;
      condition.kind = ProceduralKind::DamengTriggerCondition;
      condition.scope = scope;
      condition.expression = expressionUntil({")"});
      if (completionSite && completionSite->offset >= conditionStart && completionSite->offset <= token().range.begin)
        completionSite->damengTriggerCondition = true;
      if (condition.expression.begin == condition.expression.end && !completionRecovery)
        fail("expected a trigger WHEN condition");
      need(")");
      condition.origin = {start, tokens[at - 1].range.end};
      trigger.condition = node(std::move(condition));
    }
    completionKeywords({"DECLARE", "BEGIN"});
    out.model.rootBody = block(false, out.model.name.back());
    need(";");
    out.model.origin = {0, tokens[at - 1].range.end};
    leave();
  }


} // namespace quesail::sql::compiler::routine_detail
