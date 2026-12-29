#include "../dialects/ext/sqlserver_query_hints.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "frontends.hpp"
#include "../dialects/ext/sqlserver_keywords.hpp"
#include "../dialects/ext/sqlserver_type_methods.hpp"
#include "../dialects/ext/sqlserver_session.hpp"
#include "../parser/sql_literal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <set>
namespace quesail::sql::compiler {
ModelStatement SQLServerParser::triggerModeStatement() {
  ModelStatement statement;
  statement.kind = StatementKind::Alter;
  auto &mode = statement.mutExt().sqlServerTriggerMode.emplace();
  mode.enabled = eat("ENABLE");
  if (!mode.enabled) expect("DISABLE");
  expect("TRIGGER");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ALL"};
  if (!eat("ALL")) {
    do {
      syntaxNode();
      auto name = qualifiedName();
      if (name.size() > 2) fail("a trigger allows at most one schema qualifier");
      mode.names.push_back(canon(name));
    } while (eat(","));
  }
  expect("ON");
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"DATABASE"};
    if (context_.options.sqlServerAtLeast(10)) nameCompletionProbe_->keywords.emplace_back("ALL SERVER");
  }
  if (eat("DATABASE")) {
    mode.scope = SqlServerTriggerScope::Database;
  } else if (at("ALL")) {
    if (!context_.options.sqlServerAtLeast(10))
      fail("trigger control on ALL SERVER requires SQL Server 2008 or later", DiagnosticCode::UnsupportedVersion);
    take();
    expect("SERVER");
    mode.scope = SqlServerTriggerScope::Server;
  } else {
    const auto rel = referencedName(NameCompletionKind::Relation);
    mode.relationOrigin = {rel.front().range.begin, rel.back().range.end};
    mode.relation = canon(rel);
    if (mode.relation.size() > 3) fail("trigger target accepts at most three name parts");
  }
  if (mode.scope != SqlServerTriggerScope::Relation &&
      std::any_of(mode.names.begin(), mode.names.end(), [](const auto &name) { return name.size() != 1; }))
    fail("database and server triggers are not schema-qualified", DiagnosticCode::InvalidQueryShape);
  return statement;
}
std::optional<ModelStatement> SQLServerParser::extendedDdlStatement() {
  if (at("BACKUP") || at("RESTORE")) return DialectAstParser::parseMaintenance(*this);
  if (at("TRUNCATE") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if (at("WITH", i) && at("(", i + 1) && at("PARTITIONS", i + 2))
        return DialectAstParser::parseMaintenance(*this);
    }
  }
  if (at("DROP") && at("INDEX", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("WITH", i) && at("(", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (std::optional<ModelStatement> ext; SqlServerCorpusExtensions::extendedDdl(*this, ext)) return ext;
  if (at("CREATE")) {
    std::size_t i = 1;
    if (at("UNIQUE", i)) ++i;
    if (at("CLUSTERED", i) || at("NONCLUSTERED", i)) ++i;
    if (at("INDEX", i)) {
      for (std::size_t j = i + 1; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j) {
        if (at("WITH", j) && at("(", j + 1))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if (at("SET") && !sessionStatementAhead()) {
    if (at("ROWCOUNT", 1) || at("SHOWPLAN_XML", 1) || at("SHOWPLAN_ALL", 1) ||
        at("SHOWPLAN_TEXT", 1) || at("DISABLE_DEF_CNST_CHK", 1) || at("DATEFORMAT", 1) ||
        at("DATEFIRST", 1) || at("DEADLOCK_PRIORITY", 1) || at("LOCK_TIMEOUT", 1) ||
        at("TEXTSIZE", 1) || at("QUERY_GOVERNOR_COST_LIMIT", 1) ||
        at("NOEXEC", 1) || at("LANGUAGE", 1) || at("FIPS_FLAGGER", 1) ||
        at("FMTONLY", 1) || at("PARSEONLY", 1) || at("IDENTITY_INSERT", 1) ||
        at("CONTEXT_INFO", 1) || at("OFFSETS", 1) || at("REMOTE_PROC_TRANSACTIONS", 1) ||
        at("FORCEPLAN", 1))
      return DialectAstParser::parseSession(*this);
  }
  if (at("UPDATE") && (at("OPENQUERY", 1) || at("OPENDATASOURCE", 1)))
    return DialectAstParser::parseExtendedUpdate(*this);
  if (at("GRANT") || at("REVOKE") || at("DENY")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("EXTERNAL", i) && at("MODEL", i + 1))
        return DialectAstParser::parseGrantRevoke(*this);
    }
  }
  if (at("CREATE") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("AS", i) && (at("EDGE", i + 1) || at("NODE", i + 1) || at("CLONE", i + 1))) ||
          (at("CONNECTION", i) && at("(", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER");
  const bool addSensitivity = at("ADD") && at("SENSITIVITY", 1) && at("CLASSIFICATION", 2);
  if (!create && !alter && !at("DROP") && !addSensitivity) return {};
  std::size_t off = (create && at("OR", 1) && at("ALTER", 2)) ? 3 : 1;
  auto wordAt = [&](std::size_t i) -> std::string {
    return (cursor_ + i < tokens_.size()) ? asciiUpper(tokens_[cursor_ + i].value) : std::string{};
  };
  const auto w1 = wordAt(off), w2 = wordAt(off + 1), w3 = wordAt(off + 2);
  if (w1 == "TRIGGER" && (create || alter || at("DROP")))
    return DialectAstParser::parseRoutineBlock(*this, false);
  const bool singleObj =
      w1 == "CERTIFICATE" || w1 == "CREDENTIAL" || w1 == "LOGIN" || w1 == "USER" ||
      w1 == "ROLE" || w1 == "AUDIT" || w1 == "QUEUE" || w1 == "SERVICE" ||
      w1 == "CONTRACT" || w1 == "ROUTE" || w1 == "ENDPOINT" || w1 == "ASSEMBLY" ||
      w1 == "AGGREGATE" || w1 == "DEFAULT" || w1 == "RULE" || w1 == "SYNONYM" ||
      w1 == "FEDERATION" || (w1 == "MESSAGE" && w2 == "TYPE");
  const bool doubleObj =
      (w1 == "SYMMETRIC" && w2 == "KEY") || (w1 == "ASYMMETRIC" && w2 == "KEY") ||
      (w1 == "MASTER" && w2 == "KEY") || (w1 == "SERVER" && w2 == "ROLE") ||
      (w1 == "APPLICATION" && w2 == "ROLE") || (w1 == "FULLTEXT" && (w2 == "CATALOG" || w2 == "INDEX" || w2 == "STOPLIST")) ||
      (w1 == "RESOURCE" && (w2 == "POOL" || w2 == "GOVERNOR")) || (w1 == "WORKLOAD" && (w2 == "GROUP" || w2 == "CLASSIFIER")) ||
      (w1 == "SERVER" && w2 == "AUDIT") || (w1 == "DATABASE" && w2 == "AUDIT") ||
      (w1 == "EVENT" && (w2 == "SESSION" || w2 == "NOTIFICATION")) || (w1 == "BROKER" && w2 == "PRIORITY") ||
      (w1 == "SECURITY" && w2 == "POLICY") || (w1 == "SENSITIVITY" && w2 == "CLASSIFICATION") ||
      (w1 == "AVAILABILITY" && w2 == "GROUP") || (w1 == "CRYPTOGRAPHIC" && w2 == "PROVIDER") ||
      (w1 == "SPATIAL" && w2 == "INDEX") || (w1 == "XML" && w2 == "INDEX") ||
      (w1 == "SEMANTIC" && w2 == "INDEX") ||
      (w1 == "VECTOR" && w2 == "INDEX") || (w1 == "JSON" && w2 == "INDEX") ||
      (w1 == "COLUMNSTORE" && w2 == "INDEX") ||
      (w1 == "EXTERNAL" && (w2 == "DATA" || w2 == "FILE" || w2 == "TABLE" ||
                            w2 == "LIBRARY" || w2 == "LANGUAGE" || w2 == "MODEL" ||
                            w2 == "RESOURCE"));
  const bool tripleObj =
      (w1 == "XML" && w2 == "SCHEMA" && w3 == "COLLECTION") ||
      (w1 == "DATABASE" && w2 == "ENCRYPTION" && w3 == "KEY") ||
      (w1 == "COLUMN" && (w2 == "MASTER" || w2 == "ENCRYPTION") && w3 == "KEY") ||
      (w1 == "DATABASE" && w2 == "SCOPED" && w3 == "CREDENTIAL") ||
      (w1 == "SEARCH" && w2 == "PROPERTY" && w3 == "LIST") ||
      (w1 == "REMOTE" && w2 == "SERVICE" && w3 == "BINDING") ||
      (w1 == "PRIMARY" && w2 == "XML" && w3 == "INDEX") ||
      ((w1 == "CLUSTERED" || w1 == "NONCLUSTERED") && w2 == "COLUMNSTORE" && w3 == "INDEX");
  bool createDbExt = false;
  if (create && w1 == "DATABASE") {
    for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("WITH", i) || at("CONTAINMENT", i) || at("COLLATE", i) || at("ON", i) ||
          (at("AS", i) && (at("SNAPSHOT", i + 1) || at("COPY", i + 1)))) {
        createDbExt = true;
        break;
      }
  }
  if (!singleObj && !doubleObj && !tripleObj && !addSensitivity && !(alter && w1 == "DATABASE") && !createDbExt) return {};
  return DialectAstParser::parseAdminDdl(*this);
}

const SqlServerSetSpelling *sqlServerSetSpelling(SqlServerSetOption option) {
  const auto found = std::find_if(sqlServerSetSpellings.begin(), sqlServerSetSpellings.end(),
                                  [&](const auto &entry) { return entry.option == option; });
  return found == sqlServerSetSpellings.end() ? nullptr : &*found;
}
const SqlServerSetSpelling *sqlServerSetSpelling(std::string_view word, bool statistics) {
  const auto upper = asciiUpper(word);
  const auto found = std::find_if(sqlServerSetSpellings.begin(), sqlServerSetSpellings.end(),
                                  [&](const auto &entry) { return !entry.babelfish && entry.statistics == statistics && entry.name == upper; });
  return found == sqlServerSetSpellings.end() ? nullptr : &*found;
}
std::optional<bool> sqlServerSessionChange(const SqlServerSet &setting, SqlServerSetOption requested) {
  const bool bundled = requested == SqlServerSetOption::QuotedIdentifier || requested == SqlServerSetOption::AnsiNulls;
  for (const auto option : setting.options)
    if (option == requested || (bundled && option == SqlServerSetOption::AnsiDefaults))
      return setting.enabled;
  return {};
}
bool SQLServerParser::sessionStatementAhead() const {
  if (!at("SET")) return false;
  const auto &option = tokens_.at(cursor_ + 1);
  return at("STATISTICS", 1) ||
      (option.kind == TokenKind::Word && sqlServerSetSpelling(option.value, false));
}
ModelStatement SQLServerParser::sessionStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::SqlServerSetStatement, current().range.begin);
  expect("SET");
  const bool statistics = eat("STATISTICS");
  auto setting = std::make_shared<SqlServerSet>();
  do {
    if (setting->options.size() >= context_.options.limits.columnsPerQuery)
      fail("SET option count exceeds the list limit", DiagnosticCode::ResourceLimit);
    const auto *spelling = current().kind == TokenKind::Word
        ? sqlServerSetSpelling(current().value, statistics) : nullptr;
    if (!spelling)
      fail(statistics ? "expected IO, PROFILE, TIME or XML for SET STATISTICS"
                      : "expected a SQL Server SET option");
    take();
    setting->options.push_back(spelling->option);
  } while (eat(","));
  setting->enabled = eat("ON");
  if (!setting->enabled) expect("OFF");
  ModelStatement statement;
  statement.kind = StatementKind::SqlServerSet;
  statement.mutExt().sqlServerSet = std::move(setting);
  return statement;
}
ExprId Parser::sqlServerStringAgg(QualifiedName name, std::size_t begin) {
  const auto feature = [&](SqlFeature required) {
    return featureStatus(context_.dialect, context_.options, required) == FeatureStatus::Available;
  };
  if (!feature(SqlFeature::SqlServerStringAgg))
    fail("STRING_AGG requires SQL Server 2017 or later", DiagnosticCode::UnsupportedVersion);
  if (at("DISTINCT") || at("ALL"))
    fail("SQL Server STRING_AGG has no DISTINCT or ALL argument quantifier");
  const auto value = expression();
  requireScalar(value);
  expect(",");
  const auto separator = expression();
  requireScalar(separator);
  expect(")");
  std::vector<ExprId> operands{value, separator};
  std::shared_ptr<AggregateInputOrder> order;
  if (eat("WITHIN")) {
    CstSpanGuard wgCst(*this, cst::SyntaxKind::WithinGroupClause, previous().range.begin);
    if (!feature(SqlFeature::SqlServerStringAggOrder))
      fail("STRING_AGG WITHIN GROUP requires database compatibility level 110 or later",
           DiagnosticCode::UnsupportedVersion);
    expect("GROUP");
    expect("(");
    expect("ORDER");
    expect("BY");
    order = std::make_shared<AggregateInputOrder>();
    order->placement = AggregateOrderPlacement::WithinGroup;
    order->arguments = 2;
    do {
      if (order->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail("STRING_AGG sort key limit exceeded", DiagnosticCode::ResourceLimit);
      auto key = orderItem();
      const auto &sort = astExpr(key.expression);
      if (sort.kind == ExprKind::Number || sort.kind == ExprKind::String || sort.kind == ExprKind::Null) {
        context_.report(DiagnosticCode::InvalidQueryShape, sort.origin,
                        "STRING_AGG WITHIN GROUP requires a nonconstant ORDER BY expression");
        throw ParseFailure{};
      }
      operands.push_back(key.expression);
      order->ordering.push_back({key.descending, {}, key.explicitAscending});
    } while (eat(","));
    expect(")");
  }
  if (at("OVER") || at("FILTER")) fail("SQL Server STRING_AGG does not accept OVER or FILTER");
  auto call = makeExpr(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  call.extraMut().aggregateInputOrder = std::move(order);
  return node(std::move(call));
}
std::vector<SqlServerDynamicParameter> Parser::sqlServerDynamicParameterDeclarations() {
  std::vector<SqlServerDynamicParameter> output;
  std::set<std::string> names;
  if (current().kind == TokenKind::End) return output;
  do {
    if (output.size() >= context_.options.limits.columnsPerQuery)
      fail("dynamic SQL parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
    if (current().kind != TokenKind::Parameter || current().value.size() < 2 ||
        current().value.front() != '@')
      fail("sp_executesql parameter declaration requires a local name");
    SqlServerDynamicParameter parameter;
    auto name = take();
    parameter.origin = name.range;
    parameter.name = std::move(name.value);
    const auto key = context_.names.sqlServerScalarCaseSensitive == false ? asciiUpper(parameter.name) : parameter.name;
    if (!names.insert(key).second)
      fail("sp_executesql parameter is declared more than once", DiagnosticCode::RoutineArgumentName);
    const auto syntax = typeSpec();
    auto specification = syntax;
    auto type = resolveDeclaredType(specification, Dialect::SQLServer, TypeUse::Signature);
    if (!type.error.empty()) fail(std::move(type.error), DiagnosticCode::InvalidQueryShape);
    parameter.type = std::make_shared<const SqlType>(std::move(type.type));
    parameter.typeName = context_.source.slice(syntax.origin);
    parameter.typeParts = std::move(specification.name);
    parameter.hasDefault = eat("=");
    if (parameter.hasDefault) {
      const bool negative = eat("-");
      const auto kind = current().kind;
      if (kind != TokenKind::Number && (negative ||
          (kind != TokenKind::String && kind != TokenKind::Word &&
           kind != TokenKind::Identifier && kind != TokenKind::BinaryLiteral)))
        fail("sp_executesql parameter defaults require a literal value");
      take();
    }
    parameter.output = eat("OUTPUT") || eat("OUT");
    if (!parameter.output) parameter.readOnly = eat("READONLY");
    if (parameter.readOnly && !context_.options.sqlServerAtLeast(10)) {
      context_.report(DiagnosticCode::UnsupportedVersion, previous().range,
                      "table-valued parameters require SQL Server 2008 or later");
      throw ParseFailure{};
    }
    if (parameter.readOnly && (parameter.type->family != TypeFamily::Unknown || parameter.hasDefault ||
                               parameter.typeParts.size() > 2 || !specification.arguments.empty() ||
                               !specification.modifiers.empty())) {
      context_.report(DiagnosticCode::InvalidQueryShape, previous().range, parameter.hasDefault
          ? "a table-valued parameter cannot declare a literal default"
          : "READONLY requires a table-valued parameter");
      throw ParseFailure{};
    }
    output.push_back(std::move(parameter));
  } while (eat(","));
  if (current().kind != TokenKind::End)
    fail("trailing tokens in sp_executesql parameter declarations");
  return output;
}
std::vector<SqlServerResultDefinition> Parser::sqlServerResultDefinitions() {
  expect("(");
  std::vector<SqlServerResultDefinition> definitions;
  const auto report = [&](SourceRange where, const std::string &message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, where, message});
  };
  do {
    if (definitions.size() >= context_.options.limits.statements)
      fail("EXECUTE result set count exceeds the statement limit", DiagnosticCode::ResourceLimit);
    syntaxNode();
    SqlServerResultDefinition definition;
    definition.origin.begin = current().range.begin;
    if (completionNameAhead())
      nameCompletionProbe_->sqlServerExecKeywords = {"(", "AS OBJECT", "AS TYPE", "AS FOR XML"};
    if (eat("(")) {
      std::vector<SqlServerResultColumn> columns;
      do {
        if (columns.size() >= context_.options.limits.columnsPerQuery)
          fail("EXECUTE result column count exceeds the column limit", DiagnosticCode::ResourceLimit);
        syntaxNode();
        SqlServerResultColumn column;
        const auto name = namePart();
        column.origin.begin = name.range.begin;
        column.name = name.text;
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecResultType = true;
        column.type = typeSpec();
        const auto resolved = resolveDeclaredType(column.type, Dialect::SQLServer);
        if (!resolved.error.empty()) report(column.type.origin, resolved.error);
        if (completionNameAhead())
          nameCompletionProbe_->sqlServerExecKeywords = {"COLLATE", "NULL", "NOT NULL"};
        if (eat("COLLATE")) {
          const auto collation = collationName().front();
          column.collation = collation.text;
          const auto category = valueCategory(resolved.type);
          if (resolved.error.empty() && category != ValueType::String && category != ValueType::Unknown)
            report(collation.range, "COLLATE requires a character result column type");
          if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NULL", "NOT NULL"};
        }
        if (eat("NOT")) {
          if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NULL"};
          expect("NULL");
          column.nullable = false;
        } else if (eat("NULL")) {
          column.nullable = true;
        }
        column.origin.end = previous().range.end;
        columns.push_back(std::move(column));
      } while (eat(","));
      expect(")");
      definition.shape = std::move(columns);
    } else {
      expect("AS");
      if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"OBJECT", "TYPE", "FOR XML"};
      if (eat("FOR")) {
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"XML"};
        expect("XML");
        definition.shape = SqlServerResultXml{};
      } else {
        SqlServerResultReference reference;
        const bool tableType = eat("TYPE");
        if (tableType) reference.kind = SqlServerResultReference::Kind::TableType;
        else expect("OBJECT");
        noteReferencedName(tableType ? NameCompletionKind::TypeObject : NameCompletionKind::Relation);
        reference.origin.begin = current().range.begin;
        reference.name.push_back(namePart().text);
        while (eat(".")) {
          if (!tableType && reference.name.size() == 1 && at(".")) {
            take();
            reference.name.emplace_back();
          }
          if (reference.name.size() >= (tableType ? 2u : 4u))
            fail(tableType ? "AS TYPE accepts at most one schema qualifier"
                           : "too many qualifiers for an AS OBJECT reference");
          reference.name.push_back(namePart(true).text);
        }
        reference.origin.end = previous().range.end;
        if (!tableType && (reference.name.size() > 3 ||
                           (!reference.name.back().empty() && reference.name.back().front() == '#')))
          report(reference.origin, "AS OBJECT requires a persistent object on the local SQL Server");
        definition.shape = std::move(reference);
      }
    }
    definition.origin.end = previous().range.end;
    definitions.push_back(std::move(definition));
  } while (eat(","));
  expect(")");
  return definitions;
}
void Parser::sqlServerDynamicCallHeader(ModelStatement &statement) {
  auto &system = *statement.mutExt().sqlServerExecute->spExecuteSql;
  const auto &module = statement.routine;
  // The two system arguments are consumed in source order. Named binding
  // applies to the parameters of the inner batch, starting at slot three.
  const auto argument = [&](std::size_t index) -> ExprId {
    if (index >= statement.arguments.size()) return 0;
    auto id = statement.arguments[index];
    const auto &value = astExpr(id);
    if (value.kind == ExprKind::NamedArgument) id = value.operands.front();
    const auto &input = astExpr(id);
    return input.kind == ExprKind::OutputArgument ? input.operands.front() : id;
  };
  system.statement = argument(0);
  system.declarations = argument(1);
  system.parametersKnown = !system.declarations;
  if (system.declarations) {
    const auto &declarations = astExpr(system.declarations);
    if (declarations.kind == ExprKind::String) {
      Compilation formal(Dialect::SQLServer, declarations.value, context_.options,
                         "<sp_executesql parameter declarations>");
      formal.names.sqlServerScalarCaseSensitive = context_.names.sqlServerScalarCaseSensitive;
      const auto map = SqlLiteralMap::create(Dialect::SQLServer, context_.options,
          context_.source.text(), declarations.origin, declarations.value.size(), [&] { checkStop(context_); });
      const auto sourceRange = [&](SourceRange range) {
        return map ? map->sourceRange(range).value_or(declarations.origin) : declarations.origin;
      };
      lex(formal);
      if (formal.diagnostics.empty()) {
        try {
          system.parameters = createParser(formal)->sqlServerDynamicParameterDeclarations();
          for (auto &parameter : system.parameters) parameter.origin = sourceRange(parameter.origin);
          system.parametersKnown = true;
        } catch (const ParseFailure &) {
          // The diagnostic below maps the inner declaration offset to the call.
        }
      }
      if (!formal.diagnostics.empty() &&
          analysisDiagnostics_.size() < context_.options.limits.diagnostics) {
        const auto &issue = formal.diagnostics.front();
        analysisDiagnostics_.push_back({issue.code, sourceRange(issue.range), issue.message});
      }
    }
  }
  if (nameCompletionProbe_ && system.statement) {
    const auto &command = astExpr(system.statement);
    if (command.kind == ExprKind::String && nameCompletionProbe_->offset == command.origin.begin) {
      nameCompletionProbe_->sqlServerDynamicLiteral = true;
      if (module.size() == 3)
        nameCompletionProbe_->sqlServerDynamicDatabase = module.front();
      if (system.parametersKnown) nameCompletionProbe_->sqlServerDynamicParameters = system.parameters;
    }
  }
}
ModelStatement Parser::sqlServerExecuteStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::CallStatement, current().range.begin);
  take(); // EXEC or EXECUTE.
  ModelStatement statement;
  statement.kind = StatementKind::Call;
  auto &execute = statement.mutExt().sqlServerExecute.emplace(); QualifiedName moduleParts;
  const auto local = [](const Token &token) {
    return token.kind == TokenKind::Parameter && token.value.size() > 1 && token.value.front() == '@';
  };
  if (local(current()) && at("=", 1)) {
    execute.returnStatus = primary();
    expect("=");
  }
  if (eat("(")) {
    if (execute.returnStatus) fail("dynamic EXECUTE cannot assign a module return status");
    auto &dynamic = execute.dynamic.emplace();
    do {
      if (dynamic.command.size() >= context_.options.limits.columnsPerQuery)
        fail("dynamic EXECUTE command fragment limit exceeded", DiagnosticCode::ResourceLimit);
      if (!local(current()) && current().kind != TokenKind::String)
        fail("dynamic EXECUTE requires a character string literal or local variable");
      dynamic.command.push_back(primary());
    } while (eat("+"));
  } else if (local(current())) {
    execute.moduleVariable = primary();
  } else {
    noteReferencedName(NameCompletionKind::Procedure);
    moduleParts.push_back(namePart());
    while (eat(".")) {
      if (moduleParts.size() >= 4)
        fail("SQL Server module names have at most four components");
      if (at("."))
        moduleParts.push_back({"", false, current().range});
      else
        moduleParts.push_back(namePart(true));
    }
    for (std::size_t i = 0; i < moduleParts.size(); ++i) {
      const auto &part = moduleParts[i];
      if (part.text.empty() &&
          (i + 2 != moduleParts.size() || moduleParts.size() < 3))
        fail("only a middle schema name can be omitted in EXECUTE");
      statement.routine.push_back(part.text.empty() ? std::string{} : canon(part));
    }
  }

  const auto &module = moduleParts;
  const auto modulePart = [&](std::size_t index) {
    return asciiUpper(module.at(index).text);
  };
  const bool masterAlias = module.size() == 3 && modulePart(0) == "MASTER" &&
      (modulePart(1).empty() || modulePart(1) == "DBO");
  if (!module.empty() && module.size() <= 3 && modulePart(module.size() - 1) == "SP_EXECUTESQL" &&
      (module.size() == 1 || modulePart(module.size() - 2) == "SYS" || masterAlias))
    execute.spExecuteSql.emplace();

  const bool arguments = execute.dynamic ? eat(",")
      : !at(";") && !at("WITH") && current().kind != TokenKind::End && !sqlServerImplicitStatementStart(current());
  if (arguments) {
    std::unordered_set<std::string> named;
    do {
      if (statement.arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("EXECUTE argument limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      const auto argBegin = current().range.begin;
      std::optional<NamePart> parameter;
      const bool association = local(current()) && at("=", 1);
      const auto noteArgument = [&](std::optional<std::string> valueParameter = {}) {
        if (!completionNameAhead() || moduleParts.empty()) return;
        CallArgumentSite site{{}, statement.arguments.size(), named, true, association};
        site.sqlServerValueParameter = std::move(valueParameter);
        for (const auto &part : moduleParts)
          site.routine.push_back(part.text);
        if (execute.spExecuteSql && execute.spExecuteSql->parametersKnown && site.index >= 2) {
          site.sqlServerDynamicFormals = execute.spExecuteSql->parameters;
          site.precedingNames.clear();
          for (std::size_t i = 2; i < statement.arguments.size(); ++i) {
            const auto &supplied = astExpr(statement.arguments[i]);
            if (supplied.kind == ExprKind::NamedArgument)
              site.precedingNames.emplace(supplied.name.front());
          }
        }
        nameCompletionProbe_->callArgument = std::move(site);
      };
      noteArgument();
      if (association) {
        const auto token = take();
        const auto name = token.value.substr(1);
        parameter = NamePart{name, false, token.range};
        expect("=");
        noteArgument(name);
        named.insert(name);
      } else if (!named.empty()) {
        fail("a positional argument cannot follow a named argument");
      }
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->sqlServerExecValue = true;

      ExprId value;
      const bool variable = local(current());
      if (eat("DEFAULT")) {
        value = node(ExprKind::Default, previous().range, {}, {}, {});
      } else if (eat("-")) {
        const auto sign = previous().range.begin;
        if (current().kind != TokenKind::Number) fail("expected numeric literal after minus");
        auto number = take();
        value = node(ExprKind::Number, {sign, number.range.end}, "-" + number.value, {}, {});
      } else if (variable || current().kind == TokenKind::Variable || current().kind == TokenKind::String ||
                 current().kind == TokenKind::Number || current().kind == TokenKind::BinaryLiteral || at("NULL")) {
        value = primary();
      } else if (current().kind == TokenKind::Word && nameToken() && !at("(", 1) && !at("OUT") && !at("OUTPUT") && !at("WITH")) {
        const auto w = take();
        value = node(ExprKind::String, w.range, w.value, {}, {});
      } else if (current().kind == TokenKind::Symbol && !current().value.empty() && current().value.front() == '$') {
        fail("SQL Server currency literals require a dedicated type model", DiagnosticCode::UnsupportedSyntax);
      } else {
        fail("EXECUTE arguments require a literal, variable or DEFAULT");
      }
      if (eat("OUT") || eat("OUTPUT")) {
        if (!variable) fail("EXECUTE OUTPUT requires a local variable");
        const auto begin = astExpr(value).origin.begin;
        value = node(ExprKind::OutputArgument, {begin, previous().range.end}, {}, {}, {value});
      }
      if (parameter)
        value = node(ExprKind::NamedArgument, {argBegin, previous().range.end}, "=", {*parameter}, {value});
      statement.arguments.push_back(value);
      if (execute.spExecuteSql && statement.arguments.size() == 2) sqlServerDynamicCallHeader(statement);
    } while (eat(","));
  }
  const auto noteLocalCommand = [&] {
    if (!nameCompletionProbe_ || !execute.dynamic || execute.dynamic->linkedServer ||
        execute.dynamic->principalKind != SqlServerExecutionPrincipal::None ||
        execute.dynamic->command.size() != 1 || !statement.arguments.empty()) return;
    const auto &command = astExpr(execute.dynamic->command.front());
    nameCompletionProbe_->sqlServerDynamicLiteral =
        command.kind == ExprKind::String && nameCompletionProbe_->offset == command.origin.begin;
  };
  if (execute.dynamic) {
    auto &dynamic = *execute.dynamic;
    if (current().kind == TokenKind::End) noteLocalCommand();
    expect(")");
    if (eat("AS")) {
      if (eat("USER")) dynamic.principalKind = SqlServerExecutionPrincipal::User;
      else {
        expect("LOGIN");
        dynamic.principalKind = SqlServerExecutionPrincipal::Login;
      }
      expect("=");
      if (current().kind != TokenKind::String)
        fail("EXECUTE AS requires a principal string literal");
      dynamic.principal = primary();
    }
    if (eat("AT")) {
      const auto server = namePart();
      dynamic.linkedServer = server.text;
    }
  }
  if (eat("WITH")) {
    do {
      if (completionNameAhead()) {
        if (!execute.recompile) nameCompletionProbe_->sqlServerExecKeywords.push_back("RECOMPILE");
        if (context_.options.sqlServerAtLeast(11) && execute.resultSets == SqlServerResultSets::Default)
          nameCompletionProbe_->sqlServerExecKeywords.push_back("RESULT SETS");
      }
      if (eat("RECOMPILE")) {
        if (execute.recompile) fail("duplicate EXECUTE RECOMPILE option");
        execute.recompile = true;
      } else {
        if (!context_.options.sqlServerAtLeast(11))
          fail("EXECUTE RESULT SETS requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
        const auto resultBegin = current().range.begin;
        expect("RESULT");
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"SETS"};
        expect("SETS");
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NONE", "UNDEFINED", "("};
        if (execute.resultSets != SqlServerResultSets::Default)
          fail("duplicate EXECUTE RESULT SETS option");
        if (eat("NONE")) execute.resultSets = SqlServerResultSets::None;
        else if (eat("UNDEFINED")) execute.resultSets = SqlServerResultSets::Undefined;
        else {
          execute.resultSets = SqlServerResultSets::Defined;
          execute.resultDefinitions =
              std::make_shared<const std::vector<SqlServerResultDefinition>>(sqlServerResultDefinitions());
        }
        execute.resultSetsOrigin = {resultBegin, previous().range.end};
      }
    } while (eat(","));
  }
  if (at(";") || current().kind == TokenKind::End) {
    noteLocalCommand();
    if (execute.spExecuteSql && statement.arguments.size() < 2) sqlServerDynamicCallHeader(statement);
  }
  return statement;
}
std::string_view sqlServerOutputName(SqlServerOutputMode mode) {
  switch (mode) {
  case SqlServerOutputMode::Browse: return "BROWSE";
  case SqlServerOutputMode::JsonAuto: return "JSON AUTO";
  case SqlServerOutputMode::JsonPath: return "JSON PATH";
  case SqlServerOutputMode::XmlRaw: return "XML RAW";
  case SqlServerOutputMode::XmlAuto: return "XML AUTO";
  case SqlServerOutputMode::XmlExplicit: return "XML EXPLICIT";
  case SqlServerOutputMode::XmlPath: return "XML PATH";
  }
  return {};
}
SqlType sqlServerSerializedType(const SqlServerOutput &output) {
  SqlType type;
  if (output.typedXml)
    type.opaqueName = {"xml"};
  else {
    type.family = TypeFamily::VarCharacter;
    type.nationalCharacter = true;
    type.lengthUnit = LengthUnit::Utf16CodeUnits;
    type.flavor = "max";
  }
  return type;
}
std::string_view sqlServerRowFunctionName(SqlServerRowFunction kind) {
  switch (kind) {
  case SqlServerRowFunction::OpenJson: return "OPENJSON";
  case SqlServerRowFunction::StringSplit: return "STRING_SPLIT";
  case SqlServerRowFunction::GenerateSeries: return "GENERATE_SERIES";
  case SqlServerRowFunction::ContainsTable: return "CONTAINSTABLE";
  case SqlServerRowFunction::FreeTextTable: return "FREETEXTTABLE";
  case SqlServerRowFunction::XmlNodes: return "nodes";
  case SqlServerRowFunction::UserDefined: return {};
  }
  return {};
}
bool Parser::sqlServerTableFunctionAhead() const {
  if (context_.dialect != Dialect::SQLServer) return false;
  if (current().kind == TokenKind::Parameter && at(".", 1) &&
      (at("(", 3) || (nameCompletionProbe_ && cursor_ + 2 < tokens_.size() &&
       tokens_[cursor_ + 2].range.begin == nameCompletionProbe_->offset))) return true;
  if ((at("CONTAINSTABLE") || at("FREETEXTTABLE") || at("CHANGETABLE")) && at("(", 1)) return true;
  if (!nameToken()) return false;
  auto end = std::size_t{1};
  while (at(".", end) && end < 9) end += 2;
  const bool legacyLock = sqlServerLegacyHintAhead(end) && at(")", end + 2);
  const bool methodProbe = end > 1 && nameCompletionProbe_ && cursor_ + end - 1 < tokens_.size() &&
      previous().kind == TokenKind::Word && asciiUpper(previous().value) == "APPLY" &&
      tokens_[cursor_ + end - 1].range.begin == nameCompletionProbe_->offset;
  return (at("(", end) && !legacyLock) || methodProbe;
}
ModelTable Parser::sqlServerTableFunctionSource() {
  const auto start = current().range.begin;
  CstSpanGuard tvfCst(*this, cst::SyntaxKind::SqlServerTableFunctionClause, start);
  ModelTable source;
  auto function = std::make_shared<SqlServerTableFunctionSyntax>();
  bool recoveringXmlMethod = false; QualifiedName rawName;
  if (current().kind == TokenKind::Parameter) {
    const auto variable = take();
    const auto spelling = context_.source.slice(variable.range);
    if (spelling.empty() || spelling.front() != '@')
      fail("an XML table method requires a SQL Server variable");
    expect(".");
    auto method = namePart(true);
    if (nameCompletionProbe_ && method.range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->sqlServerXmlRowMethod = true;
      nameCompletionProbe_->sqlServerMethodReceiver = variable.range;
      method.text = "nodes";
      recoveringXmlMethod = !at("(");
    } else if (method.text != "nodes") {
      fail("expected case-sensitive XML table method nodes");
    }
    rawName = {method};
    function->kind = SqlServerRowFunction::XmlNodes;
    function->xmlReceiver = node(ExprKind::Parameter, variable.range, variable.value, {}, {});
  } else if (at("CHANGETABLE")) {
    const auto tok = take();
    setTableName(source, context_.dialect, {{tok.value, false, tok.range}});
    expect("(");
    int d = 1;
    while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) { if (--d == 0) break; } take(); }
    expect(")");
    if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    if (!source.alias.empty() && eat("(")) { do { const auto c = declaredAlias(); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, c.text, c.quoted)); source.columnAliasOrigins.push_back(c.range); } while (eat(",")); expect(")"); }
    source.sourceRange = {start, previous().range.end};
    return source;
  } else if (at("CONTAINSTABLE") || at("FREETEXTTABLE")) {
    const auto token = take();
    rawName = {{token.value, false, token.range}};
    function->kind = asciiUpper(token.value) == "CONTAINSTABLE" ? SqlServerRowFunction::ContainsTable
                                                                : SqlServerRowFunction::FreeTextTable;
  } else {
    const bool apply = previous().kind == TokenKind::Word && asciiUpper(previous().value) == "APPLY";
    rawName = referencedName(NameCompletionKind::RowFunction);
    if (rawName.size() > 3)
      fail("remote table-valued functions are unavailable in SQL Server", DiagnosticCode::UnsupportedSyntax);
    if (apply && nameCompletionProbe_ && rawName.size() > 1 &&
        rawName.back().range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->sqlServerXmlRowMethod = true;
      nameCompletionProbe_->sqlServerMethodReceiver =
          SourceRange{start, rawName[rawName.size() - 2].range.end};
      rawName.back().text = "nodes";
      recoveringXmlMethod = !at("(");
    }
  }
  if (rawName.size() == 1 && !rawName.front().quoted) {
    const auto spelling = asciiUpper(std::string(rawName.front().text));
    for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit, SqlServerRowFunction::GenerateSeries})
      if (spelling == sqlServerRowFunctionName(kind)) function->kind = kind;
  }
  if (sqlServerRowFunctionStatus(function->kind, context_.options) != FeatureStatus::Available) {
    const auto requirement = function->kind == SqlServerRowFunction::GenerateSeries
        ? " requires SQL Server 2022 and database compatibility level 160"
        : " requires SQL Server 2016 and database compatibility level 130";
    context_.report(DiagnosticCode::UnsupportedVersion, rawName.front().range,
                    std::string(sqlServerRowFunctionName(function->kind)) + requirement);
    throw ParseFailure{};
  } setTableName(source, context_.dialect, rawName);
  if (!recoveringXmlMethod) expect("(");
  if (recoveringXmlMethod) {
    // The completion copy has a synthetic XQuery literal in place of an
    // unwritten argument list. The original document remains untouched.
    const auto end = previous().range.end;
    function->arguments.push_back(node(ExprKind::String, {end, end}, "/", {}, {}));
  } else if (sqlServerRankedFullText(function->kind)) {
    sqlServerFullTextTableArguments(*function);
    expect(")");
  } else if (!eat(")")) {
    do {
      syntaxNode();
      if (at("DISTINCT") || at("ALL"))
        fail("table-valued function arguments cannot use aggregate set quantifiers");
      if (function->kind == SqlServerRowFunction::OpenJson && function->arguments.size() == 1 &&
          completionNameAhead())
        nameCompletionProbe_->sqlServerJsonPath = true;
      if (function->kind == SqlServerRowFunction::StringSplit && function->arguments.size() == 2 &&
          completionNameAhead() && featureStatus(context_.dialect, context_.options,
              SqlFeature::SqlServerStringSplitOrdinal) == FeatureStatus::Available) {
        nameCompletionProbe_->keywords = {"1", "0"};
        nameCompletionProbe_->keywordPunctuation = true;
      }
      ExprId argument;
      if (function->kind == SqlServerRowFunction::UserDefined && eat("DEFAULT"))
        argument = node(ExprKind::Default, previous().range, {}, {}, {});
      else {
        argument = expression();
        requireScalar(argument);
      }
      function->arguments.push_back(argument);
    } while (eat(","));
    expect(")");
  }
  if (function->kind == SqlServerRowFunction::OpenJson && eat("WITH")) {
    expect("(");
    do {
      syntaxNode();
      if (function->columns.size() >= context_.options.limits.columnsPerQuery)
        fail("OPENJSON output column limit exceeded", DiagnosticCode::ResourceLimit);
      SqlServerTableFunctionSyntax::Column column;
      column.origin.begin = current().range.begin;
      column.name = namePart();
      column.type = typeSpec(); if (eat("COLLATE")) (void)collationName();
      if (current().kind == TokenKind::String) column.path = primary();
      const bool jsonTarget = nameCompletionProbe_ && sqlServerJsonFragmentType(column.type);
      if (completionNameAhead()) {
        nameCompletionProbe_->sqlServerJsonKeywords = true;
        nameCompletionProbe_->sqlServerJsonPath = !column.path;
        if (jsonTarget) nameCompletionProbe_->keywords = {"AS JSON"};
      }
      if (eat("AS")) {
        if (jsonTarget && completionNameAhead()) {
          nameCompletionProbe_->sqlServerJsonKeywords = true;
          nameCompletionProbe_->keywords = {"JSON"};
        }
        expect("JSON");
        column.asJson = true;
      }
      column.origin.end = previous().range.end;
      function->columns.push_back(std::move(column));
    } while (eat(","));
    expect(")");
  }
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  if (!source.alias.empty() && at("(")) {
    if (function->kind != SqlServerRowFunction::UserDefined && function->kind != SqlServerRowFunction::XmlNodes)
      fail("built-in SQL Server table functions do not accept output column alias lists");
    take();
    do {
      syntaxNode();
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("table function output alias limit exceeded", DiagnosticCode::ResourceLimit);
      const auto c = declaredAlias(); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, c.text, c.quoted)); source.columnAliasOrigins.push_back(c.range);
    } while (eat(","));
    expect(")");
  }
  auto mf = std::make_shared<ModelSqlServerTableFunction>(); mf->kind = function->kind; mf->arguments = std::move(function->arguments); mf->xmlReceiver = function->xmlReceiver; if (rawName.size() >= 2) mf->receiverOrigin = {start, rawName[rawName.size() - 2].range.end};
  if (auto &ft = function->fullText) { auto &t = mf->fullText.emplace(); t.relation = canonicalNames(context_.dialect, ft->relation); t.relationOrigin = ft->relationOrigin; t.target = ft->target; t.language = ft->language; t.limit = ft->limit; for (const auto &c : ft->columns) t.columns.push_back({canonicalIdentifier(context_.dialect, c.name.text, c.name.quoted), c.origin}); }
  for (auto &c : function->columns) mf->columns.push_back({canonicalIdentifier(context_.dialect, c.name.text, c.name.quoted), std::move(c.type), c.path, c.asJson, c.origin});
  source.sqlServerFunction = std::move(mf); pivotClause(source); unpivotClause(source);
  source.sourceRange = {start, previous().range.end};
  return source;
}
bool SQLServerParser::nameToken() const {
  if (current().kind==TokenKind::Word && sqlServerReservedWord(asciiUpper(current().value))) {
    const auto u = asciiUpper(current().value);
    if (u != "PIVOT" && u != "UNPIVOT" && u != "REVERT" && u != "TABLESAMPLE") return false;
  }
  return Parser::nameToken();
}
void SQLServerParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  if (context_.options.extension != SqlExtension::None || type.name.empty() || type.name.size() > 2 ||
      asciiUpper(type.name.back()) != "JSON") return;
  if (type.name.size() == 2 && asciiUpper(type.name.front()) != "SYS") return;
  // A user-defined alias called json can exist on older servers. Only a
  // sys-qualified name unambiguously requests the engine type there.
  if (!context_.options.sqlServerAtLeast(17)) {
    if (type.name.size() == 1) return;
    context_.report(DiagnosticCode::UnsupportedVersion, type.origin, "sys.json requires SQL Server 2025 or later");
    throw ParseFailure{};
  }
  if (!type.arguments.empty() || !type.modifiers.empty() || type.arrayDimensions) {
    context_.report(DiagnosticCode::InvalidQueryShape, type.origin, "SQL Server json accepts no type parameters");
    throw ParseFailure{};
  }
}
bool SQLServerParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) {
  if (at("GENERATED") && at("ALWAYS", 1) && at("AS", 2) && at("ROW", 3)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    take(); take(); take(); take();
    (void)(eat("START") || eat("END"));
    eat("HIDDEN");
    return true;
  }
  if (eat("SPARSE") || eat("FILESTREAM") || eat("ROWGUIDCOL") || eat("HIDDEN")) {
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    return true;
  }
  if (at("NOT") && at("FOR", 1) && at("REPLICATION", 2)) {
    take(); take(); take();
    return true;
  }
  if (at("COLUMN_SET") && at("FOR", 1) && at("ALL_SPARSE_COLUMNS", 2)) {
    take(); take(); take();
    return true;
  }
  if (at("CONSTRAINT") && at("DEFAULT", 2)) {
    take(); (void)namePart(true); take();
    (void)expression(0, false, false);
    if (at("WITH") && at("VALUES", 1)) { take(); take(); }
    return true;
  }
  if ((at("MASKED") || at("ENCRYPTED")) && at("WITH", 1) && at("(", 2)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    take(); take(); expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    return true;
  }
  if (!sqlServerLocalTableDefinition_ && eat("INDEX")) {
    (void)namePart(true); (void)(eat("CLUSTERED") || eat("NONCLUSTERED")); eat("HASH");
    auto skipP = [&]() { if (!eat("(")) return; int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) { if (--d == 0) break; } take(); } expect(")"); };
    skipP(); if (eat("INCLUDE")) skipP(); if (eat("WITH")) skipP();
    if (eat("ON") && current().kind != TokenKind::End && !at(",") && !at(")") && !at(";")) take();
    return true;
  }
  return false;
}

bool SQLServerParser::customTableOption(ModelDdl &ddl) {
  if (SqlServerCorpusExtensions::tableOption(*this, ddl)) return true;
  if (!at("WITH") || !at("(", 1) || at("DISTRIBUTION", 2)) return false;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  take();
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) { if (--depth == 0) break; }
    take();
  }
  expect(")");
  if (eat("ON") && current().kind != TokenKind::End && !at(";")) take();
  (void)SqlServerCorpusExtensions::tableOption(*this, ddl);
  return true;
}

void SQLServerParser::customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  SqlServerCorpusExtensions::constraintTail(*this, constraint);
}

bool SQLServerParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (nameCompletionProbe_ && context_.options.extension == SqlExtension::None && at("(") &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset &&
      (type.name.size() == 1 || (type.name.size() == 2 &&
          asciiUpper(type.name.front()) == "SYS"))) {
    const auto name = asciiUpper(type.name.back());
    if (name == "NVARCHAR" || name == "VARCHAR" || name == "VARBINARY") {
      nameCompletionProbe_->keywords = {"MAX"};
      nameCompletionProbe_->keywordPunctuation = true;
    }
  }
  if (type.name.empty() || asciiUpper(type.name.back()) != "XML" ||
      (type.name.size() > 1 && (type.name.size() != 2 ||
          asciiUpper(type.name.front()) != "SYS"))) return false;
  expect("(");
  auto syntax = std::make_shared<BasicSqlServerXmlType<std::vector<std::string>>>();
  if (completionNameAhead() && !at("DOCUMENT") && !at("CONTENT"))
    nameCompletionProbe_->keywords = {"CONTENT", "DOCUMENT"};
  if (eat("DOCUMENT")) syntax->mode = SqlServerXmlMode::Document;
  else if (eat("CONTENT")) syntax->mode = SqlServerXmlMode::Content;
  for (const auto &part : qualifiedName()) syntax->collection.push_back(canonicalIdentifier(context_.dialect, part.text, part.quoted));
  if (syntax->collection.size() > 2)
    fail("an XML schema collection accepts at most one schema qualifier");
  expect(")");
  type.sqlServerXml = std::move(syntax);
  return true;
}
ExprId SQLServerParser::postfix(ExprId base) {
  const auto &initial = astExpr(base);
  if (nameCompletionProbe_ && (initial.kind == ExprKind::Name || initial.kind == ExprKind::Call) &&
      initial.name.size() > 1 && initial.nameRange(initial.name.size() - 1).begin == nameCompletionProbe_->offset) {
    auto candidate = initial;
    nameCompletionProbe_->sqlServerMethodReceiver = SourceRange{initial.origin.begin, initial.nameRange(initial.name.size() - 2).end};
    candidate.kind = ExprKind::Call;
    candidate.name.back() = "GetLevel";
    return node(std::move(candidate));
  }
  for (;;) {
    const auto &input = astExpr(base);
    const auto begin = input.origin.begin;
    const auto receiverRange = input.origin;
    const bool methodProbe = nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
        tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset;
    bool scoped = false;
    std::optional<SqlServerMethodOwner> typeOwner;
    QualifiedName name;
    if (at("::") && input.kind == ExprKind::Name) {
      std::vector<std::string> owner = input.name;
      typeOwner = sqlServerMethodOwner(owner);
      if (!typeOwner || std::none_of(sqlServerTypeMethods.begin(), sqlServerTypeMethods.end(),
              [&](const auto &method) { return method.owner == *typeOwner && method.staticMethod; })) {
        if (methodProbe) return base;
        take();
        auto member = namePart(true);
        name = exprNameAsQualified(input);
        name.push_back(member);
        if (eat("(")) {
          std::vector<ExprId> args;
          if (!at(")")) do {
            if (eat("DEFAULT")) args.push_back(node(ExprKind::Default, previous().range, {}, {}, {}));
            else args.push_back(expression());
          } while (eat(","));
          expect(")");
          base = node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(args));
        } else {
          base = node(ExprKind::Name, {begin, member.range.end}, {}, std::move(name), {});
        }
        continue;
      }
      name = exprNameAsQualified(input);
      scoped = true;
    } else if (!(at(".") && (at("(", 2) || methodProbe) &&
                 (input.kind == ExprKind::Parameter || input.kind == ExprKind::SqlServerTypeMethod ||
                  (previous().kind == TokenKind::Symbol && previous().value == ")" &&
                   previous().range.end >= input.origin.end)))) {
      return base;
    }
    take();
    std::vector<ExprId> arguments;
    if (!scoped) arguments.push_back(base);
    if (methodProbe) {
      if (scoped) nameCompletionProbe_->sqlServerStaticMethod = typeOwner;
      else nameCompletionProbe_->sqlServerMethodReceiver = receiverRange;
      if (!at("(", 1)) {
        const auto marker = take();
        name.push_back({scoped ? "GetRoot" : "GetLevel", false, marker.range});
        return node(ExprKind::SqlServerTypeMethod, {begin, marker.range.end}, scoped ? "::" : ".",
                     std::move(name), std::move(arguments));
      }
    }
    name.push_back(namePart(true));
    expect("(");
    if (!eat(")")) {
      do {
        if (arguments.size() >= context_.options.limits.columnsPerQuery)
          fail("type method argument limit exceeded", DiagnosticCode::ResourceLimit);
        arguments.push_back(expression());
      } while (eat(","));
      expect(")");
    }
    base = node(ExprKind::SqlServerTypeMethod, {begin, previous().range.end}, scoped ? "::" : ".",
                 std::move(name), std::move(arguments));
    if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::SqlServerTypeMethodExpr, {begin, previous().range.end});
  }
}
bool SQLServerParser::functionNameToken() const {
  if (current().kind==TokenKind::Word && (at("COALESCE") || at("NULLIF") || at("ISNULL") || at("LEFT") ||
      at("RIGHT") || at("CONTAINS") || at("FREETEXT") || at("CONVERT") || at("TRY_CONVERT") ||
      (at("OPTION") && at("(", 1)))) return true;
  return Parser::defaultFunctionNameToken();
}
bool SQLServerParser::contextualIdentifier(std::string_view word) const {
  static const std::set<std::string_view> kCtx{
      "RETURNING","TRUE","FALSE","VALUE","TYPE","PIVOT","UNPIVOT","REVERT","TABLESAMPLE","START",
      "SKIP","PERSISTED","MINVALUE","MAXVALUE","ISNULL","INCREMENT","INCLUDE","CYCLE","CONNECT","CACHE",
      "ZONE","TIME","TIES","SHARE","SEQUENCE","ROWS","ROW","PRIOR","PARTITION",
      "ONLY","NEXT","LOCK","LAST","GENERATED","FIRST","FILTER","AT","ALWAYS"};
  return kCtx.count(asciiUpper(std::string(word))) > 0;
}
Parser::DdlGrammar SQLServerParser::ddlGrammar() const {
  DdlGrammar g;
  g.sqlserver = true;
  return g;
}
Parser::DmlGrammar SQLServerParser::dmlGrammar() const {
  DmlGrammar g;
  g.updateFrom = true;
  g.output = true;
  g.qualifiedAssignment = true;
  g.naturalUsing = false;
  return g;
}
void SQLServerParser::selectAfterProjections(ModelStatement &query, bool embedded) {
  if (context_.options.extension != SqlExtension::None || !eat("INTO")) return;
  if (embedded) fail("SQL Server SELECT INTO belongs to the first SELECT of the outer statement");
  if (!query.projections.empty() && query.projections.front().sqlServerAssignment)
    fail("SELECT INTO cannot assign local variables", DiagnosticCode::InvalidQueryShape);
  const auto begin = previous().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::IntoClause, begin);
  auto &ddl = query.ddl.emplace();
  ddl.object = ObjectKind::Table;
  QualifiedName target;
  if (at(".", 1) && at(".", 2)) {
    target.push_back(namePart()); expect(".");
    const auto gap = current().range.begin;
    target.push_back({"", false, {gap, gap}});
    expect(".");
    target.push_back(namePart(true));
  } else target = referencedName(NameCompletionKind::AliasDeclaration);
  if (target.size() > 3) fail("SELECT INTO cannot create a table on a remote server");
  if (eat("ON")) namePart();
  const auto &name = target.back().text;
  ddl.temporary = !name.empty() && name.front() == '#';
  ddl.globalTemporary = name.compare(0, 2, "##") == 0;
  setDdlName(ddl, context_.dialect, target);
  ddl.sqlServerSelectInto = SourceRange{begin, previous().range.end};
}

void SQLServerParser::finishDialectStatement(ModelStatement &statement) {
  if (statement.kind != StatementKind::Select || !statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (!ddl.sqlServerSelectInto && !ddl.sapAseSelectInto &&
      !(ddl.fabricWarehouseTable && ddl.fabricWarehouseTable->selectInto)) return;
  // Wrap the complete source (including WITH and set operands) as a write.
  ModelStatement command;
  command.kind = StatementKind::Create;
  command.origin = statement.origin;
  command.ddl = std::move(statement.ddl);
  statement.ddl.reset();
  command.source = storeQuery(std::move(statement));
  statement = std::move(command);
}

void SQLServerParser::selectPrefix(ModelStatement &s) {
  if (at("TOP")) { const auto l = sqlServerTopLimit(true); s.limit = l.count; s.offset = l.offset; s.limitSyntax = l.syntax; s.limitWithTies = l.withTies; s.limitUnit = l.unit; s.rowNumberRange = l.rowNumberRange; }
}
void SQLServerParser::dmlTop(ModelStatement &statement) {
  if (context_.options.extension != SqlExtension::None) return Parser::defaultDmlTop(statement);
  if (at("TOP")) { const auto l = sqlServerTopLimit(false); statement.limit = l.count; statement.offset = l.offset; statement.limitSyntax = l.syntax; statement.limitWithTies = l.withTies; statement.limitUnit = l.unit; statement.rowNumberRange = l.rowNumberRange; }
}
RowLimit SQLServerParser::sqlServerTopLimit(bool select) {
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, current().range.begin);
  expect("TOP");
  const bool parenthesized = eat("(");
  if (!parenthesized && (!select || (current().kind != TokenKind::Number && !(current().kind == TokenKind::Parameter && current().value == "?"))))
    fail("TOP requires parentheses for this expression or statement");
  // A bare TOP consumes one constant. In TOP 1 +1, +1 is the projection,
  // whereas TOP (1+1) owns the complete parenthesized count expression.
  RowLimit limit;
  limit.count = parenthesized ? topExpression() : primary();
  if (parenthesized) expect(")");
  const bool native = context_.options.extension == SqlExtension::None;
  if (native && completionNameAhead()) nameCompletionProbe_->expressionKeywords.push_back("PERCENT");
  if (at("PERCENT")) {
    validateTopPercent();
    take();
    limit.unit = RowLimitUnit::Percent;
  }
  if (select && native && completionNameAhead()) nameCompletionProbe_->expressionKeywords.push_back("WITH TIES");
  if ((select || at("TIES", 1) || at("APPROX", 1) || at("APPROXIMATE", 1)) && eat("WITH")) {
    if (!eat("TIES") && !eat("APPROX")) expect("APPROXIMATE");
    if (!select) fail("TOP WITH TIES requires a SELECT statement", DiagnosticCode::InvalidQueryShape);
    limit.withTies = true;
  }
  limit.syntax = LimitSyntax::Top;
  return limit;
}
ExprId SQLServerParser::topExpression() {
  if (context_.options.extension == SqlExtension::None && at("SELECT")) {
    const auto begin = current().range.begin;
    const auto query = nestedQuery();
    auto scalar = makeExpr(ExprKind::Subquery, {begin, previous().range.end}, {}, {}, {});
    scalar.query = query;
    return node(std::move(scalar));
  }
  return Parser::limitValue();
}
void SQLServerParser::validateTopPercent() const {
  if (context_.options.extension != SqlExtension::None)
    fail("TOP PERCENT requires percentage-based row limiting", DiagnosticCode::UnsupportedSyntax);
}
ExprId SQLServerParser::limitValue() {
  if (at("ROW") || at("ROWS") || at("ONLY") || at("OFFSET") || at("FETCH") || at(")"))
    fail("expected a SQL Server row-count/offset expression");
  const auto root=expression(51);
  if (context_.options.extension == SqlExtension::None) {
    requireScalar(root);
    return root;
  }
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(context_);
    const auto &value=astExpr(work.back());
    work.pop_back();
    const bool scalar=value.kind==ExprKind::Number || value.kind==ExprKind::Parameter;
    const bool sign=value.kind==ExprKind::Unary && (value.value=="+" || value.value=="-");
    const bool arithmetic=value.kind==ExprKind::Binary &&
        (value.value=="+" || value.value=="-" || value.value=="*" || value.value=="/" || value.value=="%");
    if (!scalar && !sign && !arithmetic)
      fail("SQL Server pagination currently covers numeric literals/arithmetic and parameters; other expression scope requires further validation",
           DiagnosticCode::UnsupportedSyntax);
    work.insert(work.end(),value.operands.begin(),value.operands.end());
  }
  return root;
}
void SQLServerParser::pagination(ModelStatement &s) {
  if (s.limitSyntax == LimitSyntax::Top && (at("OFFSET") || at("FETCH")))
    fail("TOP and OFFSET/FETCH cannot appear in the same SQL Server query",
         context_.options.extension == SqlExtension::None ? DiagnosticCode::InvalidQueryShape : DiagnosticCode::UnsupportedSyntax);
  if (context_.options.extension == SqlExtension::None && !context_.options.sqlServerAtLeast(11) && at("OFFSET"))
    fail("OFFSET/FETCH requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
  offsetFetch(s, true);
  if (context_.options.extension != SqlExtension::None && s.limitSyntax==LimitSyntax::Fetch) {
    std::vector<ExprId> work;
    if (s.limit) work.push_back(s.limit);
    if (s.offset) work.push_back(s.offset);
    while (!work.empty()) {
      checkStop(context_);
      const auto &value=astExpr(work.back());
      work.pop_back();
      if (value.kind==ExprKind::Number && value.value.find_first_not_of("0123456789")!=std::string::npos)
        fail("SQL Server OFFSET/FETCH decimal and floating-point coercion requires further validation",DiagnosticCode::UnsupportedSyntax);
      work.insert(work.end(),value.operands.begin(),value.operands.end());
    }
  }
}
void Parser::sqlServerQueryHints(ModelStatement &s) {
  if (context_.dialect != Dialect::SQLServer || context_.options.extension != SqlExtension::None ||
      !eat("OPTION")) return;
  CstSpanGuard hintCst(*this, cst::SyntaxKind::SqlServerQueryHintClause, previous().range.begin);
  expect("(");
  using Kind = SqlServerQueryHintKind;
  std::set<Kind> seen;
  do {
    const auto begin = current().range.begin;
    const SqlServerHintSpec *match = nullptr;
    for (const auto &spec : sqlServerHintSpecs) {
      const auto count = keywordPhraseLength(spec.spelling);
      if (!count) continue;
      match = &spec;
      if (!seen.insert(spec.kind).second)
        fail("duplicate SQL Server query hint");
      for (std::size_t i = 0; i < count; ++i) take();
      break;
    }
    if (!match) {
      auto skipHintParen = [&]() {
        if (!eat("(")) return false;
        int d = 1;
        while (d > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++d;
          else if (at(")")) --d;
          take();
        }
        return true;
      };
      if (at("PARAMETERIZATION") && (at("SIMPLE", 1) || at("FORCED", 1))) { take(); take(); continue; }
      if (at("USE") && at("PLAN", 1) && cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 2].kind == TokenKind::String) { take(); take(); take(); continue; }
      if ((at("LABEL") || at("MIN_GRANT_PERCENT") || at("MAX_GRANT_PERCENT")) && at("=", 1)) {
        take(); take();
        if (current().kind == TokenKind::String || current().kind == TokenKind::Number) take();
        continue;
      }
      if ((at("EXPAND") && at("VIEWS", 1)) || (at("ROBUST") && at("PLAN", 1)) ||
          ((at("FORCE") || at("DISABLE")) && (at("EXTERNALPUSHDOWN", 1) || at("SCALEOUTEXECUTION", 1)))) { take(); take(); continue; }
      if (at("FORCE") && ((at("DISTRIBUTED", 1) && at("PLAN", 2)) || (at("SINGLE", 1) && at("NODE", 2) && at("PLAN", 3)))) {
        take(); take(); take(); if (at("PLAN")) take(); continue;
      }
      if (at("FOR") && at("TIMESTAMP", 1) && at("AS", 2) && at("OF", 3) && cursor_ + 4 < tokens_.size() && tokens_[cursor_ + 4].kind == TokenKind::String) {
        take(); take(); take(); take(); take(); continue;
      }
      if (at("IGNORE_NONCLUSTERED_COLUMNSTORE_INDEX") || at("NO_PERFORMANCE_SPOOL") || at("DISABLE_OPTIMIZED_PLAN_FORCING")) { take(); continue; }
      if (at("QUERYTRACEON") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number) { take(); take(); continue; }
      if ((at("OPTIMIZE") && at("FOR", 1) && at("(", 2)) || (at("TABLE") && at("HINT", 1) && at("(", 2))) { take(); take(); (void)skipHintParen(); continue; }
      if (SqlServerCorpusExtensions::extraQueryHint(*this)) continue;
      if (at(")") || at(",") || current().kind == TokenKind::End)
        fail("expected a query hint");
      fail("unsupported SQL Server query hint", DiagnosticCode::UnsupportedSyntax);
    }
    SqlServerQueryHint hint{match->kind, {}, {}, {begin, 0}};
    if (match->kind == Kind::UseHint) {
      if (!context_.options.sqlServerAtLeast(13))
        fail("USE HINT requires SQL Server 2016 SP1 or later", DiagnosticCode::UnsupportedVersion);
      expect("(");
      do {
        if (current().kind != TokenKind::String || current().value.empty())
          fail("USE HINT requires a non-empty string for each hint name");
        syntaxNode();
        hint.names.push_back(take().value);
      } while (eat(","));
      expect(")");
    }
    if (match->number) {
      const auto argument = current().range;
      const auto value = ddlUnsignedInteger();
      if (value > 2147483647u || (match->kind == Kind::MaxRecursion && value > 32767)) {
        context_.report(DiagnosticCode::ExpectedToken, argument, "query hint argument outside the supported range",
                        match->kind == Kind::MaxRecursion ? "0..32767" : "0..2147483647", "<number>");
        throw ParseFailure{};
      }
      hint.argument = static_cast<std::uint32_t>(value);
    }
    hint.origin.end = previous().range.end;
    s.mutExt().sqlServerQueryHints.push_back(hint);
  } while (eat(","));
  expect(")");
  if (at("OPTION")) fail("expected only one OPTION clause");
}

void SQLServerParser::queryTail(ModelStatement &s) {
  Parser::queryTail(s);
  if (at("WITH") && at("(", 1) && at("DISTRIBUTED_AGG", 2)) {
    take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  }
  if (!at("FOR") || (!at("JSON", 1) && !at("XML", 1) && !at("BROWSE", 1))) return;
  if (s.ext().sqlServerOutput) fail("a query can contain only one FOR output clause");
  using Mode = SqlServerOutputMode;
  auto &output = s.mutExt().sqlServerOutput.emplace();
  output.origin.begin = take().range.begin;
  CstSpanGuard outCst(*this, at("JSON") ? cst::SyntaxKind::SqlServerJsonClauseExpr : cst::SyntaxKind::OptionClause, output.origin.begin);
  const auto optionalName = [&]() -> ExprId {
    if (!eat("(")) return 0;
    if (current().kind != TokenKind::String) fail("expected a string literal for the FOR output name");
    const auto id = primary();
    expect(")");
    return id;
  };
  if (eat("BROWSE")) {
    output.mode = Mode::Browse;
  } else if (eat("JSON")) {
    if (eat("AUTO")) output.mode = Mode::JsonAuto;
    else { expect("PATH"); output.mode = Mode::JsonPath; }
    while (eat(",")) {
      if (eat("ROOT")) {
        if (output.root || output.withoutArrayWrapper)
          fail("FOR JSON ROOT cannot repeat or be combined with WITHOUT_ARRAY_WRAPPER");
        output.root = true;
        output.rootName = optionalName();
      } else if (eat("WITHOUT_ARRAY_WRAPPER")) {
        if (output.withoutArrayWrapper || output.root)
          fail("FOR JSON WITHOUT_ARRAY_WRAPPER cannot repeat or be combined with ROOT");
        output.withoutArrayWrapper = true;
      } else if (eat("INCLUDE_NULL_VALUES")) {
        if (output.includeNullValues) fail("FOR JSON INCLUDE_NULL_VALUES cannot repeat");
        output.includeNullValues = true;
      } else fail("expected ROOT, INCLUDE_NULL_VALUES, or WITHOUT_ARRAY_WRAPPER");
    }
  } else {
    expect("XML");
    if (eat("RAW")) { output.mode = Mode::XmlRaw; output.rowName = optionalName(); }
    else if (eat("AUTO")) output.mode = Mode::XmlAuto;
    else if (eat("EXPLICIT")) output.mode = Mode::XmlExplicit;
    else { expect("PATH"); output.mode = Mode::XmlPath; output.rowName = optionalName(); }
    while (eat(",")) {
      if (eat("ROOT")) {
        if (output.root) fail("FOR XML ROOT cannot repeat");
        output.root = true;
        output.rootName = optionalName();
      } else if (eat("BINARY")) {
        if (output.binaryBase64) fail("FOR XML BINARY BASE64 cannot repeat");
        expect("BASE64");
        output.binaryBase64 = true;
      } else if (eat("TYPE")) {
        if (output.typedXml) fail("FOR XML TYPE cannot repeat");
        output.typedXml = true;
      } else if (eat("ELEMENTS")) {
        if (output.elements != XmlElementPolicy::None) fail("FOR XML ELEMENTS cannot repeat");
        if (eat("XSINIL")) output.elements = XmlElementPolicy::XsiNil;
        else if (eat("ABSENT")) output.elements = XmlElementPolicy::Absent;
        else output.elements = XmlElementPolicy::Default;
      } else if (eat("XMLDATA")) {
        if (output.xmlData) fail("FOR XML XMLDATA cannot repeat");
        output.xmlData = true;
      } else if (eat("XMLSCHEMA")) {
        if (output.xmlSchema) fail("FOR XML XMLSCHEMA cannot repeat");
        output.xmlSchema = true;
        output.schemaNamespace = optionalName();
      } else fail("expected a FOR XML output directive");
    }
  }
  if (at("ROOT") || at("INCLUDE_NULL_VALUES") || at("WITHOUT_ARRAY_WRAPPER") ||
      at("BINARY") || at("TYPE") || at("ELEMENTS") || at("XMLDATA") || at("XMLSCHEMA"))
    fail("separate FOR output directives with commas");
  if (at("FOR"))
    fail("FOR output must follow the final SELECT, ordering, and pagination");
  output.origin.end = previous().range.end;
}
std::pair<std::string, int> SQLServerParser::binaryOperator() const {
  if (at("%"))
    return {"%", 90};
  return Parser::binaryOperator();
}
int SQLServerParser::precedence(std::string_view op) const {
  if (op == "BETWEEN" || op == "IN" || op == "LIKE")
    // T-SQL search_condition combines whole predicates with NOT/AND/OR.
    // Giving LIKE the OR binding power would consume AND inside its pattern
    // operand and turn NOT column LIKE pattern into (NOT column) LIKE pattern.
    return 50;
  if (op == "IS")
    return 50;
  if (op == "UNARY")
    return 81;
  return Parser::defaultPrecedence(op);
}
ExprId Parser::sqlServerSequenceValue() {
  if (featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerSequence) != FeatureStatus::Available)
    fail("NEXT VALUE FOR requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
  const auto begin = take().range.begin;
  CstSpanGuard seqCst(*this, cst::SyntaxKind::SequenceValueExpr, begin);
  expect("VALUE");
  expect("FOR");
  auto sequence = referencedName(NameCompletionKind::Sequence);
  if (sequence.size() > 3)
    fail("NEXT VALUE FOR allows at most a database and schema qualifier");
  if (at("OVER"))
    fail("ordered NEXT VALUE FOR requires a sequence ordering model", DiagnosticCode::UnsupportedSyntax);
  return node(ExprKind::SequenceValue, {begin, previous().range.end}, "NEXT VALUE FOR",
               std::move(sequence), {});
}

bool SQLServerParser::alterDialectDdl(ModelStatement &s, ModelDdl &d) {
  if (context_.options.extension != SqlExtension::None || d.object != ObjectKind::Table) return false;
  bool matched = false;
  if (at("ALTER") && at("COLUMN", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("GENERATED", i)) { matched = true; break; }
    }
  }
  if (!matched) {
    for (std::size_t i = 0; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("CONNECTION", i) && at("(", i + 1)) { matched = true; break; }
    }
  }
  if (!matched) return false;
  DialectAstParser::parseAlterDialectDdl(*this, s, d);
  return true;
}

ExprId SQLServerParser::specializedValue() {
  if (at("MATCH") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"MATCH", false, tok.range}}, {});
  }
  if ((at("TRY_PARSE") || at("PARSE")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    const auto value = expression();
    expect("AS");
    auto type = typeSpec();
    std::vector<ExprId> args{value};
    if (eat("USING")) args.push_back(expression());
    expect(")");
    auto call = makeExpr(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
              {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
    call.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    return node(std::move(call));
  }
  return Parser::specializedValue();
}

bool SQLServerParser::dialectRowSourceAhead() const {
  return context_.options.extension == SqlExtension::None &&
         (at("OPENROWSET") || at("OPENQUERY") || at("OPENDATASOURCE") || at("VECTOR_SEARCH") || at("PREDICT")) &&
         at("(", 1);
}
ModelTable SQLServerParser::dialectRowSource() {
  ModelTable source;
  const auto fn = take();
  source.sourceRange.begin = fn.range.begin;
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) --depth;
    take();
  }
  if (eat("WITH") && at("(")) {
    take();
    depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  }
  if (eat("AS")) {
    setTableAlias(source, context_.dialect, at("ROWS") ? NamePart{take().value, false, previous().range} : namePart());
  } else if (nameToken() && !at("JOIN") && !at("INNER") && !at("LEFT") && !at("RIGHT") &&
             !at("FULL") && !at("CROSS") && !at("ON") && !at("WHERE") && !at("GROUP") &&
             !at("ORDER") && !at("HAVING") && !at("UNION") && !at("EXCEPT") &&
             !at("INTERSECT") && !at("OPTION") && !at("FOR")) {
    setTableAlias(source, context_.dialect, namePart());
  }
  if (!source.alias.empty() && eat("(")) {
    depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  }
  setTableName(source, context_.dialect, {{asciiUpper(fn.value), false, fn.range}});
  source.sourceRange.end = previous().range.end;
  return source;
}
} // namespace quesail::sql::compiler
