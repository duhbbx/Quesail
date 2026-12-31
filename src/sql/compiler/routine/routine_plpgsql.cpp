// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler::routine_detail {

void RoutineParser::postgresParameter(ProceduralSymbol &parameter) {
    const bool explicitMode = postgresArgumentMode(parameter);
    const auto start = at;
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
    if (is(",") || is(")") || is("DEFAULT") || is("=") ||
        token().kind == TokenKind::End)
      return;
    // A type parser consumes native multiword or qualified types before
    // deciding whether the first token was a parameter name.
    at = start;
    parameter.name = name();
    if (!explicitMode) postgresArgumentMode(parameter);
    parameter.type = type(parameter.typeSource, TypeUse::Signature);
  }


void RoutineParser::postgresResult() {
    if (eat("SETOF")) {
      out.model.postgresSetReturning = true;
    } else if (eat("TABLE")) {
      out.model.postgresSetReturning = true;
      for (const auto id : out.model.parameters)
        if (out.model.symbols[id].mode != ParameterMode::In)
          fail("RETURNS TABLE cannot be combined with OUT or INOUT arguments",
               DiagnosticCode::InvalidQueryShape);
      const auto start = tokens[at - 1].range.begin;
      need("(");
      std::set<std::string> columns;
      do {
        if (columns.size() >= lexed.options.limits.columnsPerQuery)
          fail("RETURNS TABLE column budget exceeded", DiagnosticCode::ResourceLimit);
        RoutineOutputColumn column;
        column.origin.begin = token().range.begin;
        column.name = name(false);
        if (!columns.insert(column.name).second || find(column.name))
          failAt({column.origin.begin, tokens[at - 1].range.end},
                 "duplicate result column: " + column.name, DiagnosticCode::DuplicateAlias);
        ProceduralSymbolId localType = 0;
        column.type = type(localType, TypeUse::Signature);
        column.origin.end = column.type.origin.end;
        out.model.postgresOutputColumns.push_back(std::move(column));
      } while (eat(","));
      need(")");
      out.model.result.name = {"record"};
      const SourceRange resultOrigin{start, tokens[at - 1].range.end};
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, resultOrigin);
      out.model.result.origin = resultOrigin;
      return;
    }
    out.model.result = type(out.model.resultTypeSource, TypeUse::Signature);
  }


void RoutineParser::postgresDynamicCommand(ProceduralAstNode &n, bool intoAllowed, const char *terminator) {
    // FOR ... IN EXECUTE and RETURN QUERY EXECUTE cannot take INTO.
    const bool loop = std::string_view(terminator) == "LOOP";
    const std::set<std::string> commandStops{"INTO", "USING", terminator};
    if (intoAllowed)
      n.expression = dynamicCommandExpression(commandStops, {"INTO", "USING"});
    else if (loop)
      n.expression = dynamicCommandExpression(commandStops, {"USING", "LOOP"});
    else
      n.expression = dynamicCommandExpression(commandStops, {"USING"});
    auto &arguments = n.dynamicSqlArguments.emplace();
    bool hasUsing = false;
    while (is("INTO") || is("USING")) {
      if (eat("INTO")) {
        if (!intoAllowed)
          fail(n.kind == ProceduralKind::QueryForSource ? "FOR IN EXECUTE cannot include INTO"
                                                       : "RETURN QUERY EXECUTE cannot have an INTO destination",
               DiagnosticCode::InvalidQueryShape);
        if (n.postgresDynamicInto)
          fail("EXECUTE can specify INTO only once", DiagnosticCode::InvalidQueryShape);
        auto &destination = n.postgresDynamicInto.emplace();
        destination.origin.begin = tokens[at - 1].range.begin;
        destination.strict = eat("STRICT");
        dynamicDestinationList(destination.targets, "EXECUTE INTO");
        destination.origin.end = tokens[at - 1].range.end;
        if (!hasUsing) completionKeywords({"USING"});
        continue;
      }
      if (hasUsing)
        fail("EXECUTE can specify USING only once", DiagnosticCode::InvalidQueryShape);
      need("USING");
      hasUsing = true;
      const std::set<std::string> stops{",", "INTO", "USING", terminator};
      do {
        if (arguments.size() >= lexed.options.limits.columnsPerQuery)
          fail("EXECUTE USING argument budget exceeded", DiagnosticCode::ResourceLimit);
        ProceduralAstNode value;
        value.kind = ProceduralKind::DynamicSqlArgument;
        value.scope = scope;
        if (intoAllowed && !n.postgresDynamicInto)
          value.expression = expressionUntil(stops, false, {"INTO"});
        else if (loop)
          value.expression = expressionUntil(stops, false, {"LOOP"});
        else
          value.expression = expressionUntil(stops);
        value.origin = value.expression;
        if (value.expression.begin == value.expression.end)
          fail("EXECUTE USING requires an argument expression");
        arguments.push_back(node(std::move(value)));
      } while (eat(","));
    }
  }


void RoutineParser::postgresRoutine() {
    if (edbProfile()) completionKeywords({"AS", "IS", "LANGUAGE"});
    const bool openGaussUnquoted =
        gaussProcedureProfile() ||
        (routineTraits().supportsOpenGaussPlSqlCompat && out.model.function);
    if (openGaussUnquoted && (is("AS") || is("IS")) && token(1).kind != TokenKind::String) {
      auto &body = out.model.gaussProcedure.emplace();
      body.isClause = is("IS");
      body.introducer = take().range;
      body.explicitDeclare = is("DECLARE");
      completionKeywords({"DECLARE", "BEGIN"});
      declareImplicit("found", "boolean");
      if (out.model.postgresTrigger) declareTriggerVariables();
      // Reuse the PL/pgSQL scope, handler and expression binder. No
      // dollar decoding, synthetic language clause or SPL defaults.
      out.model.rootBody = block(!is("BEGIN") && !hasLabel(), out.model.name.back());
      return;
    }
    std::optional<PostgresParsedLanguage> parsedLanguage;
    std::string externalLanguage;
    SourceRange externalLanguageOrigin{};
    if (eat("LANGUAGE")) {
      {
        CstSpanGuard langGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        parsedLanguage = postgresRoutineLanguage(&externalLanguage, &externalLanguageOrigin);
      }
      attributes();
    }
    if (edbProfile() && (is("IS") || (is("AS") && token(1).kind != TokenKind::String))) {
      if (parsedLanguage && !out.model.edbSpl)
        fail("an unquoted EDB procedure body requires SPL", DiagnosticCode::InvalidQueryShape);
      take();
      out.model.edbSpl = true;
      prepareEdbSplRoutine();
      completionKeywords({"BEGIN", "DECLARE", "CURSOR"});
      out.model.rootBody = block(!is("BEGIN") && !hasLabel(), out.model.name.back());
      return;
    }
    if (!eat("AS")) {
      const auto start = token().range.begin;
      if (!is("RETURN") && !(is("BEGIN") && is("ATOMIC", 1)))
        fail("expected AS, RETURN, or BEGIN ATOMIC for the PostgreSQL routine body");
      if (!lexed.options.postgresAtLeast(14))
        fail("SQL standard routines require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      if (parsedLanguage && *parsedLanguage != PostgresParsedLanguage::Sql)
        fail("a SQL standard routine body requires LANGUAGE SQL", DiagnosticCode::InvalidQueryShape);
      if (eat("RETURN")) {
        if (!out.model.function) fail("SQL procedures require a BEGIN ATOMIC body");
        out.model.postgresBody = PostgresRoutineBody::SqlReturn;
        ProceduralAstNode returned;
        returned.kind = ProceduralKind::Return;
        returned.scope = scope;
        returned.expression = statementExpression();
        returned.origin = {start, returned.expression.end};
        if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::ReturnStatement, returned.origin);
        out.model.rootBody = node(std::move(returned));
      } else {
        need("BEGIN");
        need("ATOMIC");
        out.model.postgresBody = PostgresRoutineBody::SqlAtomic;
        out.model.rootBody = sqlRoutineBlock(true);
        out.model.nodes[out.model.rootBody].syntax.origin.begin = start;
      }
      if (out.model.postgresTrigger || out.model.postgresEventTrigger)
        fail("SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      return;
    }
    Token body;
    std::optional<Token> linkSymbol;
    {
      CstSpanGuard bodyGuard(*this, cst::SyntaxKind::DialectClause, tokens[at - 1].range.begin);
      body = take();
      if (body.kind != TokenKind::String)
        failAt(body.range, "expected a string literal after AS", DiagnosticCode::ExpectedToken);
      if (eat(",")) {
        auto sym = take();
        if (sym.kind != TokenKind::String)
          failAt(sym.range, "expected a string literal for the C link symbol after ','",
                 DiagnosticCode::ExpectedToken);
        linkSymbol = std::move(sym);
      }
    }
    postgresBodyWritten = true;
    attributes();
    if (eat("LANGUAGE")) {
      if (parsedLanguage) fail("LANGUAGE was specified twice");
      {
        CstSpanGuard langGuard(*this, cst::SyntaxKind::OptionClause, tokens[at - 1].range.begin);
        parsedLanguage = postgresRoutineLanguage(&externalLanguage, &externalLanguageOrigin);
      }
      attributes();
    }
    if (!parsedLanguage && !completionRecovery) fail("quoted routines require LANGUAGE");
    if (parsedLanguage == PostgresParsedLanguage::External) {
      if (linkSymbol && externalLanguage != "c")
        failAt(linkSymbol->range, "two-argument AS 'obj_file', 'link_symbol' requires LANGUAGE c",
               DiagnosticCode::InvalidQueryShape);
      out.model.postgresBody = PostgresRoutineBody::External;
      PostgresExternalRoutine ext;
      ext.language = std::move(externalLanguage);
      ext.languageOrigin = externalLanguageOrigin;
      ext.definition = body.value;
      ext.definitionOrigin = body.range;
      if (linkSymbol) {
        ext.linkSymbol = linkSymbol->value;
        ext.linkSymbolOrigin = linkSymbol->range;
      }
      out.model.postgresExternal = std::move(ext);
      return;
    }
    if (linkSymbol)
      failAt(linkSymbol->range, "two-argument AS 'obj_file', 'link_symbol' requires LANGUAGE c",
             DiagnosticCode::InvalidQueryShape);
    if (lexed.source.text()[body.range.begin] != '$' &&
        lexed.options.extension != SqlExtension::OpenGauss)
      failAt(body.range, "quoted PostgreSQL routine bodies require a dollar delimiter",
             DiagnosticCode::UnsupportedSyntax);
    if (parsedLanguage == PostgresParsedLanguage::Sql) {
      if (out.model.postgresTrigger || out.model.postgresEventTrigger)
        failAt(body.range, "SQL-language functions cannot return trigger or event_trigger", DiagnosticCode::InvalidQueryShape);
      out.model.postgresBody = PostgresRoutineBody::SqlString;
    } else {
      for (auto &column : out.model.postgresOutputColumns) {
        ProceduralSymbol symbol;
        symbol.kind = SymbolKind::OutputParameter;
        symbol.mode = ParameterMode::Out;
        symbol.name = column.name;
        symbol.type = column.type;
        symbol.origin = column.origin;
        symbol.record = recordType(symbol.type, 0);
        column.symbol = declare(std::move(symbol));
      }
      if (!out.model.edbSpl) declareImplicit("found", "boolean");
      if (out.model.postgresTrigger) declareTriggerVariables();
      if (out.model.postgresEventTrigger) {
        declareImplicit("tg_event", "text");
        declareImplicit("tg_tag", "text");
      }
    }
    prepareEdbSplRoutine();
    postgresQuotedBody(body);
  }


void RoutineParser::postgresDirectives() {
    while (is("#")) {
      if (out.model.postgresDirectives.size() >= lexed.options.limits.statements)
        fail("PL/pgSQL compilation directive limit exceeded", DiagnosticCode::ResourceLimit);
      const auto start = take().range.begin;
      PgRoutineDirective directive;
      completionKeywords({"VARIABLE_CONFLICT", "PRINT_STRICT_PARAMS", "OPTION"});
      if (eat("VARIABLE_CONFLICT")) {
        completionKeywords({"ERROR", "USE_VARIABLE", "USE_COLUMN"});
        if (eat("ERROR")) directive.option = LocalNamePolicy::ErrorOnConflict;
        else if (eat("USE_VARIABLE")) directive.option = LocalNamePolicy::PreferLocals;
        else if (eat("USE_COLUMN")) directive.option = LocalNamePolicy::PreferColumns;
        else fail("expected ERROR, USE_VARIABLE or USE_COLUMN after #variable_conflict");
      } else if (eat("PRINT_STRICT_PARAMS")) {
        completionKeywords({"ON", "OFF"});
        if (eat("ON")) directive.option = PgPrintStrictParams{true};
        else if (eat("OFF")) directive.option = PgPrintStrictParams{false};
        else fail("expected ON or OFF after #print_strict_params");
      } else if (eat("OPTION")) {
        completionKeywords({"DUMP"});
        need("DUMP");
        directive.option = PgRoutineDebugDump{};
      } else {
        fail("expected a PL/pgSQL compilation directive after '#'");
      }
      directive.origin = {start, tokens[at - 1].range.end};
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, directive.origin);
      out.model.postgresDirectives.push_back(std::move(directive));
    }
    completionKeywords({"#VARIABLE_CONFLICT", "#PRINT_STRICT_PARAMS", "#OPTION", "DECLARE", "BEGIN"});
  }


void RoutineParser::postgresQuotedBody(const Token &body) {
    const auto bodyBegin = lexed.source.text().find('$', body.range.begin + 1) + 1;
    Compilation inner(lexed.dialect, body.value, lexed.options, "<routine body>");
    lex(inner, true, true);
    if (!inner.diagnostics.empty()) {
      for (auto diagnostic : inner.diagnostics) {
        diagnostic.range.begin += bodyBegin;
        diagnostic.range.end += bodyBegin;
        recordDiagnostic(out, lexed.options.limits.diagnostics, std::move(diagnostic));
      }
      throw Failure{};
    }
    auto outerTokens = std::move(tokens);
    auto outerAt = at;
    tokens.clear();
    for (auto token : inner.tokens)
      if (token.kind != TokenKind::Comment) {
        token.range.begin += bodyBegin;
        token.range.end += bodyBegin;
        tokens.push_back(std::move(token));
      }
    at = 0;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
    if (out.model.postgresBody == PostgresRoutineBody::SqlString) {
      out.model.rootBody = sqlRoutineBlock(false);
    } else {
      if (!out.model.edbSpl) postgresDirectives();
      const bool splDeclarations = out.model.edbSpl && !is("BEGIN") && !hasLabel();
      const std::string_view endName = out.model.edbSpl && !out.model.name.empty() ? std::string_view(out.model.name.back())
                                                                             : std::string_view{};
      out.model.rootBody = block(splDeclarations, endName);
      eat(";");
      if (token().kind != TokenKind::End) fail("trailing tokens in routine body");
    }
    tokens = std::move(outerTokens);
    at = outerAt;
    if (typeParser) typeParser->setTypeTokenStream(tokens);
  }


void RoutineParser::postgresDo() {
    const auto begin = take().range.begin;
    out.model.anonymousBlock = true;
    const auto language = [&] {
      if (postgresRoutineLanguage() != PostgresParsedLanguage::PlPgSql)
        fail("LANGUAGE SQL does not support an anonymous DO block", DiagnosticCode::UnsupportedSyntax);
    };
    completionKeywords({"LANGUAGE plpgsql"});
    const bool leadingLanguage = eat("LANGUAGE");
    if (leadingLanguage) language();
    const auto body = take();
    if (body.kind != TokenKind::String || lexed.source.text()[body.range.begin] != '$')
      failAt(body.range, "PostgreSQL DO requires a dollar-quoted PL/pgSQL body in this parser",
             DiagnosticCode::UnsupportedSyntax);
    if (!leadingLanguage) completionKeywords({"LANGUAGE plpgsql"});
    if (eat("LANGUAGE")) {
      if (leadingLanguage) fail("DO can specify LANGUAGE only once");
      language();
    }
    if (token().kind != TokenKind::End) need(";");
    out.model.origin = {begin, tokens[at - 1].range.end};
    enter();
    if (!out.model.edbSpl) declareImplicit("found", "boolean");
    postgresQuotedBody(body);
    leave();
  }


} // namespace quesail::sql::compiler::routine_detail
