#include "../parser/parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {

bool sqlServerJsonFragmentType(const BasicTypeSpec<std::vector<std::string>> &type) {
  return (type.name.size() == 1 || (type.name.size() == 2 && asciiUpper(type.name.front()) == "SYS")) &&
      asciiUpper(type.name.back()) == "NVARCHAR" && type.arguments.size() == 1 &&
      type.arguments.front().kind == TokenKind::Word && asciiUpper(type.arguments.front().value) == "MAX" &&
      type.modifiers.empty() && !type.arrayDimensions;
}

std::string sqlServerJsonReturnTypeError(const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || (!type.nameQuoted.empty() && type.nameQuoted.front()) ||
      !type.modifiers.empty() || type.arrayDimensions || type.sqlServerXml || type.lengthSemantics)
    return "JSON_VALUE RETURNING requires a supported SQL Server built-in type";
  const auto name = asciiUpper(type.name.front());
  if (!sqlServerJsonValueType(name))
    return "unsupported JSON_VALUE RETURNING type: " + name;
  if (!type.arguments.empty() && (name == "TINYINT" || name == "SMALLINT" || name == "INT" ||
      name == "BIGINT" || name == "REAL" || name == "DATE"))
    return "JSON_VALUE RETURNING " + name + " does not accept a type parameter";
  for (const auto &arg : type.arguments) {
    if (arg.kind == TokenKind::Word && asciiUpper(arg.value) == "MAX" &&
        (name == "VARCHAR" || name == "NVARCHAR")) continue;
    if (arg.kind != TokenKind::Number || arg.value.empty() ||
        arg.value.find_first_not_of("0123456789") != std::string::npos)
      return "invalid JSON_VALUE RETURNING length, precision or scale";
  }
  return resolveDeclaredType(type, Dialect::SQLServer, TypeUse::Cast).error;
}

ExprId Parser::sqlServerJsonScalarCall(QualifiedName name, std::size_t begin, const SqlServerJsonScalar &function) {
  const auto available = [&](SqlFeature feature) {
    return featureStatus(context_.dialect, context_.options, feature) == FeatureStatus::Available;
  };
  if (!available(function.feature)) {
    context_.report(DiagnosticCode::UnsupportedVersion, name.front().range,
                    std::string(function.name) + (function.feature == SqlFeature::SqlServerJsonContains
                        ? " requires SQL Server 2025 or later" : function.feature == SqlFeature::SqlServerJsonPathExists
                        ? " requires SQL Server 2022 or later" : " requires SQL Server 2016 or later"));
    throw ParseFailure{};
  }
  CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, begin);
  auto call = makeExpr(ExprKind::Call, {begin, begin}, {}, std::move(name), {});
  const auto argument = [&] {
    if (at("ALL") || at("DISTINCT") || at("*") || at(")") || at(","))
      fail("expected a scalar argument to " + std::string(function.name));
    if (function.pathIndex && call.operands.size() == function.pathIndex && completionNameAhead())
      nameCompletionProbe_->sqlServerJsonPath = true;
    const auto id = expression();
    const auto &value = astExpr(id);
    if (value.kind == ExprKind::Star) fail("JSON functions cannot consume wildcard projections");
    requireScalar(id);
    if (function.pathIndex && call.operands.size() == function.pathIndex && value.kind == ExprKind::Parameter &&
        !available(SqlFeature::SqlServerJsonVariablePath)) {
      context_.report(DiagnosticCode::UnsupportedVersion, value.origin,
                      "a variable JSON path requires SQL Server 2017 or later");
      throw ParseFailure{};
    }
    call.operands.push_back(id);
  };
  argument();
  if (function.name == "ISJSON" && eat(",")) {
    if (!available(SqlFeature::SqlServerIsJsonConstraint))
      fail("ISJSON type constraints require SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
    if (completionNameAhead()) {
      nameCompletionProbe_->sqlServerJsonKeywords = true;
      nameCompletionProbe_->keywords = {"VALUE", "ARRAY", "OBJECT", "SCALAR"};
    }
    using Kind = SqlServerJsonClause::Kind;
    auto constraint = std::make_shared<SqlServerJsonClause>();
    constraint->origin = current().range;
    if (eat("VALUE")) constraint->kind = Kind::Value;
    else if (eat("ARRAY")) constraint->kind = Kind::Array;
    else if (eat("OBJECT")) constraint->kind = Kind::Object;
    else if (eat("SCALAR")) constraint->kind = Kind::Scalar;
    else fail("ISJSON expects VALUE, ARRAY, OBJECT or SCALAR");
    call.sqlServerMut().jsonClause = std::move(constraint);
  } else {
    while (call.operands.size() < function.maximum && eat(",")) {
      if (function.name == "JSON_CONTAINS" && call.operands.size() == 3 && completionNameAhead())
        nameCompletionProbe_->sqlServerJsonSearchMode = true;
      argument();
    }
    if (call.operands.size() < function.minimum)
      fail("missing argument to " + std::string(function.name), DiagnosticCode::RoutineArgumentCount);
  }
  if (at(",")) fail("too many arguments to " + std::string(function.name), DiagnosticCode::RoutineArgumentCount);
  const auto note = [&](const char *choice) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->sqlServerJsonKeywords = true;
    nameCompletionProbe_->keywords = {choice};
  };
  if (function.name == "JSON_VALUE" || function.name == "JSON_QUERY") {
    const bool returning = function.name == "JSON_VALUE";
    const bool enabled = available(SqlFeature::SqlServerJsonPathClauses);
    if (enabled) note(returning ? "RETURNING" : "WITH ARRAY WRAPPER");
    if (at(returning ? "RETURNING" : "WITH")) {
      if (!enabled)
        fail("JSON_VALUE RETURNING and JSON_QUERY WITH ARRAY WRAPPER require SQL Server 2025 or later",
             DiagnosticCode::UnsupportedVersion);
      auto clause = std::make_shared<SqlServerJsonClause>();
      clause->origin = take().range;
      CstSpanGuard clCst(*this, returning ? cst::SyntaxKind::ReturningClause : cst::SyntaxKind::OptionClause, clause->origin.begin);
      if (returning) {
        clause->kind = SqlServerJsonClause::Kind::Returning;
        if (completionNameAhead()) nameCompletionProbe_->sqlServerJsonReturnType = true;
        auto type = typeSpec();
        const auto lowered = type;
        const auto problem = sqlServerJsonReturnTypeError(lowered);
        if (!problem.empty()) {
          context_.report(DiagnosticCode::InvalidQueryShape, type.origin, problem);
          throw ParseFailure{};
        }
        call.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
      } else {
        clause->kind = SqlServerJsonClause::Kind::ArrayWrapper;
        note("ARRAY WRAPPER");
        expect("ARRAY");
        note("WRAPPER");
        expect("WRAPPER");
      }
      clause->origin.end = previous().range.end;
      call.sqlServerMut().jsonClause = std::move(clause);
    }
  }
  expect(")");
  call.origin = {begin, previous().range.end};
  if (at("OVER") || at("FILTER") || at("WITHIN"))
    fail("scalar JSON calls do not accept window or aggregate clauses");
  return node(std::move(call));
}

ExprId Parser::sqlServerJsonConstructor(QualifiedName name, std::size_t begin, SqlServerJsonSyntax function) {
  const bool object = function.object;
  const bool aggregate = function.feature == SqlFeature::SqlServerJsonAggregate;
  if (featureStatus(context_.dialect, context_.options, function.feature) != FeatureStatus::Available)
    fail(aggregate ? "SQL Server JSON aggregates require SQL Server 2025 or later"
                   : "JSON constructors require SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
  const bool returning = featureStatus(context_.dialect, context_.options,
                                       SqlFeature::SqlServerJsonReturning) == FeatureStatus::Available;
  JsonConstructorSpec syntax;
  CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, begin);
  syntax.aggregate = aggregate;
  std::vector<ExprId> args;
  const auto note = [&](std::initializer_list<const char *> choices) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->sqlServerJsonKeywords = true;
    nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  const auto policyAhead = [&] { return (at("NULL") || at("ABSENT")) && at("ON", 1); };
  if (aggregate || (!at(")") && !policyAhead() && !(at("RETURNING") && at("JSON", 1)))) {
    do {
      if (at("DISTINCT") || at("ALL")) fail("SQL Server JSON expressions do not accept function quantifiers");
      if (at(":")) fail("JSON object key is missing");
      args.push_back(expression());
      if (object) {
        note({":"});
        expect(":");
        args.push_back(expression());
      }
      if (args.size() > context_.options.limits.columnsPerQuery)
        fail("SQL Server JSON argument limit exceeded", DiagnosticCode::ResourceLimit);
    } while (!aggregate && eat(","));
  }
  if (aggregate && !object) {
    note({"ORDER BY", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
    if (eat("ORDER")) {
      note({"BY"});
      expect("BY");
      auto ordering = std::make_shared<std::vector<WindowOrdering>>();
      do {
        if (ordering->size() == context_.options.limits.columnsPerQuery)
          fail("SQL Server JSON array ordering key limit exceeded", DiagnosticCode::ResourceLimit);
        args.push_back(expression());
        const bool descending = eat("DESC");
        const bool ascending = !descending && eat("ASC");
        ordering->push_back({descending, {}, ascending});
      } while (eat(","));
      syntax.ordering = std::move(ordering);
    }
  }
  if (syntax.ordering && !syntax.ordering->back().descending && !syntax.ordering->back().explicitAscending)
    note({"ASC", "DESC", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else if (aggregate && !object && !syntax.ordering)
    note({"ORDER BY", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else if (returning)
    note({"NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else
    note({"NULL ON NULL", "ABSENT ON NULL"});
  if (policyAhead() || ((at("ABSENT") || at("NULL")) && !args.empty())) {
    syntax.nullPolicy = eat("NULL") ? JsonNullPolicy::NullOnNull : JsonNullPolicy::AbsentOnNull;
    if (syntax.nullPolicy == JsonNullPolicy::AbsentOnNull) expect("ABSENT");
    note({"ON NULL"});
    expect("ON");
    note({"NULL"});
    expect("NULL");
    if (returning) note({"RETURNING JSON"});
  }
  if (eat("RETURNING")) {
    CstSpanGuard retCst(*this, cst::SyntaxKind::ReturningClause, previous().range.begin);
    if (!returning)
      fail("RETURNING JSON requires SQL Server 2025 or later", DiagnosticCode::UnsupportedVersion);
    note({"JSON"});
    expect("JSON");
    syntax.returningJson = true;
  }
  expect(")");
  if (aggregate && at("OVER"))
    fail("SQL Server's documented JSON aggregates are grouping aggregates; OVER is unavailable here");
  if (syntax.returningJson && args.empty() && syntax.nullPolicy==JsonNullPolicy::Default)
    fail("empty JSON constructor with bare RETURNING differs between the pinned source grammar and native parser; use an explicit null policy",DiagnosticCode::UnsupportedSyntax);
  for (const auto arg : args) {
    if (astExpr(arg).kind == ExprKind::Star)
      fail("SQL Server JSON expressions require scalar values rather than wildcards");
    requireScalar(arg);
  }
  auto call = makeExpr(ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(args));
  call.extraMut().jsonConstructor = std::move(syntax);
  return node(std::move(call));
}

} // namespace quesail::sql::compiler
