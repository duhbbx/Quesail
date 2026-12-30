#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include <charconv>
#include <limits>
#include <map>

namespace quesail::sql::compiler {

PinotQueryOption PinotParser::queryOption(bool legacy, bool tableOption) {
  PinotQueryOption option;
  option.origin.begin = current().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, option.origin.begin);
  if (tableOption && (current().kind == TokenKind::String || current().kind == TokenKind::Word))
    option.name = take().value;
  else
    option.name = namePart(true).text;
  expect("=");
  option.valueOrigin.begin = current().range.begin;
  if (legacy) {
    while (current().kind != TokenKind::End && !at(",") && !at(")") &&
           !at(";") && !at("=") && !at("(")) {
      checkStop(context_);
      take();
    }
    if (current().range.begin == option.valueOrigin.begin)
      fail("expected an Apache Pinot OPTION value");
    option.kind = PinotOptionValue::Legacy;
    option.valueOrigin.end = previous().range.end;
    option.value = context_.source.slice(option.valueOrigin);
  } else {
    std::string sign;
    if (at("-") || at("+")) sign = take().value;
    if (current().kind == TokenKind::Number) {
      option.kind = PinotOptionValue::Number;
      option.value = sign + take().value;
    } else if (!sign.empty()) {
      fail("expected a numeric Apache Pinot SET value after the sign");
    } else if (current().kind == TokenKind::String) {
      option.kind = PinotOptionValue::String;
      option.value = take().value;
    } else if (at("TRUE") || at("FALSE")) {
      option.kind = PinotOptionValue::Boolean;
      option.value = take().value;
    } else {
      fail("Apache Pinot SET expects a string, number or Boolean literal");
    }
    option.valueOrigin.end = previous().range.end;
  }
  option.origin.end = option.valueOrigin.end;
  return option;
}

std::optional<ModelStatement> PinotParser::dialectStatement() {
  ModelStatement result;
  if (eat("SET")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::PinotSetOptionStatement, previous().range.begin);
    result.kind = StatementKind::PinotSetOption;
    result.setExt<PinotQueryOptions>(PinotQueryOptions{queryOption(false)});
  } else if (eat("EXPLAIN")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::ExplainStatement, previous().range.begin);
    expect("PLAN");
    expect("FOR");
    result.kind = StatementKind::Explain;
    result.source = storeQuery(select(false));
  } else {
    return tableCommand();
  }
  return result;
}

void PinotParser::validateDialectStatement(const ModelStatement &statement) {
  if (statement.kind != StatementKind::Select && statement.kind != StatementKind::Explain &&
      statement.kind != StatementKind::PinotSetOption && !statement.inspection &&
      (!statement.ddl || !statement.ddl->pinotTable))
    fail("this statement is unavailable in the Apache Pinot SQL frontend",
         DiagnosticCode::UnsupportedSyntax);
}

bool PinotParser::customAliasBoundary() const { return at("OPTION") && at("(", 1); }

void PinotParser::queryTail(ModelStatement &query) {
  limitOffset(query, true, false);
  if (!query.offset && eat("OFFSET")) {
    query.offset = Parser::limitValue();
    query.limitSyntax = LimitSyntax::LimitOffset;
  }
  if (!eat("OPTION")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  expect("(");
  PinotQueryOptions options;
  do {
    if (options.size() >= context_.options.limits.columnsPerQuery)
      fail("Apache Pinot query option limit exceeded", DiagnosticCode::ResourceLimit);
    options.push_back(queryOption(true));
  } while (eat(","));
  expect(")");
  query.setExt<PinotQueryOptions>(std::move(options));
}

namespace {
std::optional<Diagnostic> optionError(const PinotQueryOption &option, std::string_view key) {
  if (key != "TIMEOUTMS" && key != "MAXEXECUTIONTHREADS") return {};
  auto value = std::string_view(option.value);
  if (!value.empty() && value.front() == '+') value.remove_prefix(1);
  std::int64_t number = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
  if (number > 0 && parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
      (key != "MAXEXECUTIONTHREADS" || number <= std::numeric_limits<std::int32_t>::max())) return {};
  return Diagnostic{DiagnosticCode::InvalidQueryShape, option.valueOrigin,
                    "Apache Pinot option " + option.name + " requires a positive integer in range"};
}

std::optional<Diagnostic> singleStageError(const ModelStatement &query) {
  const auto error = [](SourceRange range, std::string_view feature) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, range,
        "Apache Pinot " + std::string(feature) + " are unavailable on the single-stage query engine"};
  };
  if (query.setOperation) return error(query.origin, "set operations");
  if (query.qualify) return error(query.expressions.at(query.qualify).origin, "QUALIFY");
  if (!query.ctes.empty()) return error(query.origin, "common table expressions");
  for (const auto &table : query.tables) {
    if (table.join != JoinKind::First) return error(table.sourceNameOrigin, "joins");
    if (table.query) return error(table.sourceNameOrigin, "subqueries");
  }
  if (query.distinct && (!query.groupBy.empty() || !query.groupingSets.empty()))
    return error(query.origin, "DISTINCT with GROUP BY");
  if (query.distinct)
    for (const auto &projection : query.projections) {
      const auto &expression = query.expressions.at(projection.expression);
      if (expression.kind == ExprKind::Star) return error(expression.origin, "DISTINCT wildcard projections");
    }
  for (const auto &expression : query.expressions) {
    if (expression.kind == ExprKind::Window) return error(expression.origin, "window functions");
    if (expression.query) return error(expression.origin, "subqueries");
  }
  return {};
}
} // namespace

void validatePinotRequest(Compilation &c, QueryId id) {
  auto &root = c.model.queries.at(id - 1);
  if (root.kind == StatementKind::PinotSetOption) {
    const auto &option = root.ext<PinotQueryOptions>()->front();
    if (const auto error = optionError(option, asciiUpper(option.name)))
      c.report(error->code, error->range, error->message);
    return;
  }
  if ((root.ddl && root.ddl->pinotTable) || root.inspection) {
    if (root.context.pinotRequestOptions && !root.context.pinotRequestOptions->empty())
      c.report(DiagnosticCode::InvalidQueryShape, root.origin, "Apache Pinot DDL does not accept query options");
    if (root.ddl) validatePinotTable(c, root);
    return;
  }
  const auto queryId = root.kind == StatementKind::Explain ? root.source : id;
  const auto &query = c.model.at(queryId - 1);
  std::map<std::string, const PinotQueryOption *> merged;
  if (const auto *queryOpts = query.ext<PinotQueryOptions>()) {
    for (const auto &option : *queryOpts) merged[asciiUpper(option.name)] = &option;
  }
  if (root.context.pinotRequestOptions)
    for (const auto &option : *root.context.pinotRequestOptions) merged[asciiUpper(option.name)] = &option;

  auto effective = root.context.pinotMultiStage;
  PinotQueryOptions options;
  options.reserve(merged.size());
  for (const auto &[key, option] : merged) {
    checkStop(c);
    if (key == "USEMULTISTAGEENGINE") effective = asciiUpper(option->value) == "TRUE";
    if (const auto error = optionError(*option, key)) c.report(error->code, error->range, error->message);
    options.push_back(*option);
  }
  if (!options.empty()) root.mutExt().pinotEffectiveOptions = std::make_shared<const PinotQueryOptions>(std::move(options));
  root.mutExt().pinotMultiStage = effective;

  for (std::size_t i = id - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &nested = c.model.at(i);
    if (nested.id != queryId) {
      if (const auto *nestedOpts = nested.ext<PinotQueryOptions>())
        c.report(DiagnosticCode::InvalidQueryShape, nestedOpts->front().origin,
                 "Apache Pinot OPTION must apply to the outer statement");
    }
    if (nested.kind != StatementKind::Select || effective != false) continue;
    if (const auto error = singleStageError(nested)) {
      c.report(error->code, error->range, error->message);
      break;
    }
  }
}

} // namespace quesail::sql::compiler
