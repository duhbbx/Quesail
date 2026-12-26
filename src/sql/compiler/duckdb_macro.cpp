#include "parser.hpp"

#include <unordered_set>

namespace quesail::sql::compiler {

void Parser::duckDbCreateMacro(ModelStatement &statement, ModelDdl &ddl) {
  auto macro = std::make_shared<BasicDuckDbMacro<std::string, std::vector<std::string>>>();
  ddl.object = ObjectKind::Macro;
  ddl.temporary = eat("TEMPORARY") || eat("TEMP");
  macro->functionKeyword = eat("FUNCTION");
  if (!macro->functionKeyword) expect("MACRO");
  ifNotExists(ddl);
  const auto macroName = qualifiedName();
  for (const auto &part : macroName) ddl.name.push_back(part.text);
  ddl.nameOrigin = macroName.empty() ? SourceRange{} : SourceRange{macroName.front().range.begin, macroName.back().range.end};
  if (ddl.name.size() > 4) fail("a DuckDB macro accepts at most three name qualifiers");
  if (ddl.temporary && ddl.name.size() == 3 &&
      asciiUpper(macroName.front().text) != "TEMP")
    fail("a temporary DuckDB macro can only use the temp catalog");
  expect("(");
  bool optionalParameter = false;
  std::unordered_set<std::string> declared;
  if (!eat(")")) {
    do {
      syntaxNode();
      if (macro->parameters.size() >= context_.options.limits.columnsPerQuery)
        fail("macro parameter limit exceeded", DiagnosticCode::ResourceLimit);
      auto &parameter = macro->parameters.emplace_back();
      const auto paramName = namePart();
      parameter.name = paramName.text;
      parameter.origin = paramName.range;
      if (!declared.insert(asciiUpper(paramName.text)).second)
        fail("duplicate DuckDB macro parameter", DiagnosticCode::InvalidQueryShape);
      if (!at(":=") && !at(",") && !at(")")) parameter.type = typeSpec();
      if (eat(":=")) {
        optionalParameter = true;
        parameter.defaultValue = expression();
        requireScalar(parameter.defaultValue);
      } else if (optionalParameter) {
        fail("a required macro parameter cannot follow one with a default");
      }
      parameter.origin.end = previous().range.end;
    } while (eat(","));
    expect(")");
  }
  expect("AS");
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= previous().range.end) {
    for (const auto &parameter : macro->parameters)
      nameCompletionProbe_->duckDbMacroParameters.push_back(parameter.name);
  }
  macro->table = eat("TABLE");
  if (macro->table) {
    const bool parenthesized = eat("(");
    auto query = select(parenthesized, true);
    if (parenthesized) expect(")");
    statement.source = storeQuery(std::move(query));
  } else {
    ModelStatement expressionBody;
    expressionBody.kind = StatementKind::Select;
    const auto begin = current().range.begin;
    auto &projection = expressionBody.projections.emplace_back();
    projection.expression = expression();
    requireScalar(projection.expression);
    expressionBody.origin = {begin, previous().range.end};
    statement.source = storeQuery(std::move(expressionBody));
  }
  while (eat(",")) {
    expect("(");
    if (!at(")")) {
      int pd = 1;
      while (pd > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++pd;
        else if (at(")")) { if (--pd == 0) break; }
        take();
      }
    }
    expect(")");
    expect("AS");
    if (eat("TABLE")) {
      const bool p = eat("(");
      (void)select(p, true);
      if (p) expect(")");
    } else {
      (void)expression();
    }
  }
  ddl.duckDbMacro = std::move(macro);
}

void Parser::duckDbDropMacro(ModelDdl &ddl) {
  auto macro = std::make_shared<BasicDuckDbMacro<std::string, std::vector<std::string>>>();
  ddl.object = ObjectKind::Macro;
  macro->functionKeyword = eat("FUNCTION");
  if (!macro->functionKeyword) {
    expect("MACRO");
    macro->table = eat("TABLE");
  }
  ifExists(ddl);
  if (macro->table && completionNameAhead()) nameCompletionProbe_->duckDbDropTableMacro = true;
  const auto macroName = referencedName(NameCompletionKind::FunctionObject);
  for (const auto &part : macroName) ddl.name.push_back(part.text);
  ddl.nameOrigin = macroName.empty() ? SourceRange{} : SourceRange{macroName.front().range.begin, macroName.back().range.end};
  if (ddl.name.size() > 4) fail("a DuckDB macro accepts at most three name qualifiers");
  ddl.names = {ddl.name};
  if (eat("CASCADE")) ddl.dropBehavior = DropBehavior::Cascade;
  else if (eat("RESTRICT")) ddl.dropBehavior = DropBehavior::Restrict;
  ddl.duckDbMacro = std::move(macro);
}

} // namespace quesail::sql::compiler
