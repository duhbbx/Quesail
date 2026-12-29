#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
std::optional<DuckDbLambdaFunction> duckDbLambdaFunction(const std::vector<std::string> &name) {
  using Kind = DuckDbLambdaFunction;
  if (name.empty() || name.size() > 3 ||
      (name.size() >= 2 && asciiUpper(name[name.size() - 2]) != "MAIN") ||
      (name.size() == 3 && asciiUpper(name.front()) != "SYSTEM")) return {};
  const auto word = asciiUpper(name.back());
  if (word == "LIST_TRANSFORM" || word == "LIST_APPLY" || word == "ARRAY_TRANSFORM" ||
      word == "ARRAY_APPLY" || word == "APPLY") return Kind::Transform;
  if (word == "LIST_FILTER" || word == "ARRAY_FILTER" || word == "FILTER") return Kind::Filter;
  if (word == "LIST_REDUCE" || word == "ARRAY_REDUCE" || word == "REDUCE") return Kind::Reduce;
  return {};
}
bool Parser::clickHouseLambdaAhead() const {
  if (!at("(")) {
    if (at("->", 1)) return true;
    if (context_.options.extension != SqlExtension::ClickHouse) return false;
    std::size_t off = 0;
    while (cursor_ + off + 1 < tokens_.size()) {
      const auto kind = tokens_[cursor_ + off].kind;
      if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
      if (at("->", off + 1)) return off > 0;
      if (!at(",", off + 1)) return false;
      off += 2;
    }
    return false;
  }
  // Look only through a flat identifier list. A nested expression such as
  // (f(a, b)) is an ordinary first argument, not a parameter declaration.
  std::size_t offset = 1;
  while (cursor_ + offset < tokens_.size()) {
    const auto kind = tokens_[cursor_ + offset].kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
    if (at(")", offset + 1)) return at("->", offset + 2);
    if (!at(",", offset + 1)) return false;
    offset += 2;
  }
  return false;
}
bool Parser::duckDbLambdaAhead() const {
  if (!at("LAMBDA") || cursor_ + 2 >= tokens_.size()) return false;
  const auto &first = tokens_[cursor_ + 1];
  if (first.kind != TokenKind::Word && first.kind != TokenKind::Identifier) return false;
  return at(":", 2) || at(",", 2);
}
std::uint32_t Parser::lambdaReference(const QualifiedName &name) const {
  if (name.empty()) return 0;
  const auto &wanted = name.front().text;
  for (auto index = lambdaScopes_.size(); index > lambdaVisibleFrom_; --index)
    for (const auto &parameter : lambdaScopes_[index - 1])
      if (parameter.name.text == wanted) return parameter.symbol;
  return 0;
}
void Parser::noteLambdaLocals() {
  if (lambdaScopes_.empty() || !completionNameAhead()) return;
  nameCompletionProbe_->duckDbColumnLambdaBody = duckDbColumnLambdaBody_;
  auto &locals = nameCompletionProbe_->lambdaLocals;
  locals.clear();
  std::unordered_set<std::string> seen;
  for (auto index = lambdaScopes_.size(); index > lambdaVisibleFrom_; --index)
    for (const auto &parameter : lambdaScopes_[index - 1]) {
      const auto &name = parameter.name.text;
      if (seen.insert(name).second) locals.push_back(name);
    }
}
ExprId Parser::lambdaExpression() {
  // Share lexical scopes and IR symbols, not the dialect-specific introducer.
  const bool arrow = context_.options.extension == SqlExtension::ClickHouse ||
      lexerDialectTraits(context_.dialect).isSparkSql ||
      lexerDialectTraits(context_.dialect).isTrino ||
      lexerDialectTraits(context_.dialect).isSnowflake ||
      isDorisGrammar(context_.options.extension);
  const auto start = arrow ? current().range.begin : take().range.begin;
  const bool grouped = arrow && eat("(");
  LambdaScope scope;
  std::unordered_set<std::string> names;
  do {
    if (scope.size() >= context_.options.limits.columnsPerQuery)
      fail(arrow ? "ClickHouse lambda parameter limit exceeded" : "DuckDB lambda parameter limit exceeded",
           DiagnosticCode::ResourceLimit);
    auto name = namePart();
    const auto &spelling = name.text;
    if (!names.insert(arrow ? spelling : asciiUpper(spelling)).second) {
      context_.report(DiagnosticCode::DuplicateAlias, name.range,
                      arrow ? "duplicate ClickHouse lambda parameter" : "duplicate DuckDB lambda parameter");
      throw ParseFailure{};
    }
    scope.push_back({name, ++nextLambdaSymbol_});
    if (lexerDialectTraits(context_.dialect).isSnowflake && !at(",") && !at(")")) (void)typeSpec();
  } while ((!arrow || grouped || context_.options.extension == SqlExtension::ClickHouse) && eat(","));
  if (grouped) expect(")");
  expect(arrow ? "->" : ":");
  lambdaScopes_.push_back(scope);
  struct CloseScope {
    std::vector<LambdaScope> &scopes;
    ~CloseScope() { scopes.pop_back(); }
  } close{lambdaScopes_};
  const auto body = expression();
  requireScalar(body);
  auto result = makeExpr(ExprKind::DuckDbLambda, {start, previous().range.end}, arrow ? "->" : "", {}, {body});
  if (cstRecorder_ && result.origin.end > result.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::DuckDbLambdaExpr, result.origin);
  auto params = std::make_shared<std::vector<DuckDbLambdaParameter<std::string>>>();
  params->reserve(scope.size());
  for (const auto &parameter : scope) params->push_back({parameter.name.text, parameter.symbol});
  result.duckDbMut().lambda = std::move(params);
  return node(std::move(result));
}
void validateDuckDbLambdas(Compilation &c) {
  for (const auto &query : c.model.queries) {
    std::vector<bool> used(query.expressions.size()), columnSelector(query.expressions.size());
    for (const auto &call : query.expressions) {
      checkStop(c);
      if (call.duckDbOrEmpty().columns && call.duckDbOrEmpty().columns->kind == DuckDbColumnSelectionKind::Lambda) {
        const auto id = call.operands.front();
        used[id] = columnSelector[id] = true;
        const auto &lambda = query.expressions.at(id);
        if (lambda.duckDbOrEmpty().lambda->size() > 2)
          c.report(DiagnosticCode::RoutineArgumentCount, lambda.origin,
                   "DuckDB COLUMNS lambda needs a column name and optional index");
        const auto &body = query.expressions.at(lambda.operands.front());
        if (c.model.types.get(body.sqlType).arrayDimensions || body.kind == ExprKind::Row)
          c.report(DiagnosticCode::InvalidQueryShape, body.origin, "DuckDB COLUMNS lambda result cannot be converted to BOOLEAN");
        continue;
      }
      if (call.kind != ExprKind::Call || call.argumentCount() < 2) continue;
      const auto kind = duckDbLambdaFunction(call.name);
      const auto id = call.operands[1];
      const auto &lambda = query.expressions.at(id);
      if (!kind || !lambda.duckDbOrEmpty().lambda) continue;
      used[id] = true;
      const bool reduce = *kind == DuckDbLambdaFunction::Reduce;
      const std::size_t parameters = reduce ? 2 : 1;
      if (lambda.duckDbOrEmpty().lambda->size() < parameters || lambda.duckDbOrEmpty().lambda->size() > parameters + 1)
        c.report(DiagnosticCode::RoutineArgumentCount, lambda.origin,
                 reduce ? "DuckDB reduction lambdas need accumulator, element and optional index"
                        : "DuckDB list lambdas need an element and optional index");
      if (call.argumentCount() > (reduce ? 3u : 2u) || call.distinct || call.extraOrEmpty().aggregateInputOrder)
        c.report(DiagnosticCode::RoutineArgumentCount, call.origin,
                 "invalid arguments for a DuckDB higher-order list function");
      const auto &input = query.expressions.at(call.operands.front());
      const auto &inputType = c.model.types.get(input.sqlType);
      if (!inputType.arrayDimensions &&
          (input.kind == ExprKind::Number || input.kind == ExprKind::Boolean || input.kind == ExprKind::String))
        c.report(DiagnosticCode::InvalidQueryShape, input.origin, "DuckDB higher-order list functions require a LIST or ARRAY");
      if (reduce && call.argumentCount() == 2 && input.kind == ExprKind::ArrayConstructor && input.operands.empty())
        c.report(DiagnosticCode::InvalidQueryShape, input.origin, "list_reduce on an empty list requires an initial value");
      if (reduce && call.argumentCount() == 3 && inputType.arrayDimensions == 1) {
        const auto &seed = query.expressions.at(call.operands[2]);
        const auto &seedType = c.model.types.get(seed.sqlType);
        const auto text = [](TypeFamily family) {
          return family == TypeFamily::String || family == TypeFamily::Character || family == TypeFamily::VarCharacter;
        };
        const auto numeric = [](TypeFamily family) {
          return family == TypeFamily::Integer || family == TypeFamily::Numeric || family == TypeFamily::Decimal ||
                 family == TypeFamily::Floating || family == TypeFamily::Boolean;
        };
        const bool incompatible = (text(inputType.family) && numeric(seedType.family)) ||
                                  (numeric(inputType.family) && (text(seedType.family) || seed.kind == ExprKind::String));
        if (seedType.arrayDimensions || incompatible)
          c.report(DiagnosticCode::InvalidQueryShape, seed.origin, "list_reduce initial value has no common type with the list elements");
      }
    }
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      checkStop(c);
      const auto &lambda = query.expressions[id];
      if (!lambda.duckDbOrEmpty().lambda) continue;
      if (!used[id]) {
        c.report(DiagnosticCode::UnsupportedSyntax, lambda.origin,
                 "this DuckDB lambda consumer has no local semantic model");
        continue;
      }
      std::vector<ExprId> pending = lambda.operands;
      while (!pending.empty()) {
        checkStop(c);
        const auto &part = query.expressions.at(pending.back());
        pending.pop_back();
        if (part.query) {
          c.report(DiagnosticCode::InvalidQueryShape, part.origin,
                   "DuckDB lambda expressions do not support subqueries");
          break;
        }
        if (columnSelector[id] && ((part.kind == ExprKind::Name && !part.duckDbOrEmpty().lambdaSymbol) ||
                                   part.duckDbOrEmpty().columns || part.kind == ExprKind::Star)) {
          c.report(DiagnosticCode::InvalidQueryShape, part.origin,
                   "DuckDB COLUMNS lambda can refer to lambda parameters only");
          break;
        }
        if (!part.duckDbOrEmpty().lambda || columnSelector[id])
          pending.insert(pending.end(), part.operands.begin(), part.operands.end());
      }
    }
  }
}
} // namespace quesail::sql::compiler
