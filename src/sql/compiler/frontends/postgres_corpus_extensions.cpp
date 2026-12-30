#include "postgres_corpus_extensions.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {

bool isPostgresGroupByAllTerminator(const Token &token) {
  if (token.kind == TokenKind::End) return true;
  if (token.kind == TokenKind::Symbol) {
    return token.value == ";" || token.value == ")";
  }
  if (token.kind != TokenKind::Word) return false;
  const auto word = asciiUpper(token.value);
  static constexpr std::array<std::string_view, 12> terminators{{"EXCEPT","FETCH","FOR","HAVING","INTERSECT","INTO","LIMIT","OFFSET","ORDER","QUALIFY","UNION","WINDOW"}};
  static_assert(quesail::sql::compiler::isSortedWords(terminators));
  return quesail::sql::compiler::containsSortedWord(terminators, word) > 0;
}

bool isPostgresAggregateFunctionName(std::string_view upperName) {
  static constexpr std::array<std::string_view, 41> aggregates{{"ARRAY_AGG","AVG","BIT_AND","BIT_OR","BIT_XOR","BOOL_AND","BOOL_OR","CORR","COUNT","COVAR_POP","COVAR_SAMP","EVERY","JSONB_AGG","JSONB_OBJECT_AGG","JSON_AGG","JSON_OBJECT_AGG","MAX","MIN","MODE","PERCENTILE_CONT","PERCENTILE_DISC","RANGE_AGG","RANGE_INTERSECT_AGG","REGR_AVGX","REGR_AVGY","REGR_COUNT","REGR_INTERCEPT","REGR_R2","REGR_SLOPE","REGR_SXX","REGR_SXY","REGR_SYY","STDDEV","STDDEV_POP","STDDEV_SAMP","STRING_AGG","SUM","VARIANCE","VAR_POP","VAR_SAMP","XMLAGG"}};
  static_assert(quesail::sql::compiler::isSortedWords(aggregates));
  return quesail::sql::compiler::containsSortedWord(aggregates, std::string(upperName)) > 0;
}

bool exprContainsPostgresAggregate(const Parser &p, ExprId id, std::size_t depth) {
  if (!id || depth > 64) return false;
  const auto &expr = p.astExpr(id);
  if (expr.kind == ExprKind::Subquery || expr.kind == ExprKind::Exists) return false;
  if (expr.kind == ExprKind::AggregateFilter) return true;
  if (expr.kind == ExprKind::Call) {
    if (expr.extraOrEmpty().window.has_value()) return false;
    if (expr.extraOrEmpty().withinGroup || expr.extraOrEmpty().aggregateInputOrder) return true;
    if (!expr.name.empty()) {
      const auto &last = expr.name.back();
      const auto upper = asciiUpper(last);
      if (isPostgresAggregateFunctionName(upper)) return true;
    }
  }
  for (const auto child : expr.operands) {
    if (exprContainsPostgresAggregate(p, child, depth + 1)) return true;
  }
  return false;
}

ExprId clonePostgresGroupExpr(Parser &p, ExprId id, std::size_t depth) {
  if (!id || depth > 64) return id;
  ModelExpression copy = p.astExpr(id);
  for (auto &child : copy.operands) {
    child = clonePostgresGroupExpr(p, child, depth + 1);
  }
  return p.astAddExpr(std::move(copy));
}

bool tryPopulatePostgresGroupByAll(Parser &p, ModelStatement &s, const Token &lookahead) {
  if (!isPostgresGroupByAllTerminator(lookahead)) return false;
  for (const auto &proj : s.projections) {
    if (!proj.expression) continue;
    const auto &expr = p.astExpr(proj.expression);
    if (expr.kind == ExprKind::Star) continue;
    if (expr.kind == ExprKind::Number || expr.kind == ExprKind::String ||
        expr.kind == ExprKind::Boolean || expr.kind == ExprKind::Null ||
        expr.kind == ExprKind::BinaryLiteral)
      continue;
    if (exprContainsPostgresAggregate(p, proj.expression)) continue;
    s.groupBy.push_back(clonePostgresGroupExpr(p, proj.expression));
  }
  return true;
}

std::optional<TriggerOrder> parsePostgresTriggerOrderKeyword(const Token &token) {
  if (token.kind != TokenKind::Word) return std::nullopt;
  const auto word = asciiUpper(token.value);
  if (word == "FOLLOWS") return TriggerOrder::Follows;
  if (word == "PRECEDES") return TriggerOrder::Precedes;
  return std::nullopt;
}

bool handlePostgresGroupingQuantifier(
    Parser &p,
    Compilation &context,
    ModelStatement &s,
    const std::vector<Token> &tokens,
    std::size_t &cursor,
    const std::function<bool(std::string_view, std::size_t)> &at,
    const std::function<Token()> &take,
    const std::function<void(const std::string &, DiagnosticCode)> &fail,
    cst::ParserCstEventRecorder *cstRecorder) {
  if (!(at("ALL", 0) || at("DISTINCT", 0)) ||
      !hasFeatureGrammar(context.model.sourceProfile(), SqlFeature::PostgresGroupingQuantifier)) {
    return false;
  }
  if (at("ALL", 0) && context.dialect == Dialect::PostgreSQL &&
      usesCoreSqlGrammar(context.options.extension)) {
    const auto &lookahead = tokens[std::min(cursor + 1, tokens.size() - 1)];
    if (isPostgresGroupByAllTerminator(lookahead)) {
      if (!context.options.postgresMajor || *context.options.postgresMajor < 19)
        fail("GROUP BY ALL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
      const auto allTok = take();
      if (cstRecorder && allTok.range.end > allTok.range.begin)
        cstRecorder->recordSpan(cst::SyntaxKind::GroupingSetsClause, allTok.range);
      tryPopulatePostgresGroupByAll(p, s, lookahead);
      return true;
    }
  }
  if (featureStatus(context.dialect, context.options, SqlFeature::PostgresGroupingQuantifier) ==
      FeatureStatus::RequiresNewerVersion) {
    fail("GROUP BY ALL or DISTINCT requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
  }
  const auto quantifier = at("ALL", 0) ? GroupingQuantifier::All : GroupingQuantifier::Distinct;
  const auto qRange = take().range;
  if (cstRecorder && qRange.end > qRange.begin)
    cstRecorder->recordSpan(cst::SyntaxKind::GroupingSetsClause, qRange);
  s.groupQuantifier = GroupingSetQuantifier{quantifier, qRange};
  return false;
}

bool isPostgresVariadicArgToken(bool isPostgresFamily, const Token &token, const Token &next) {
  if (!isPostgresFamily || token.kind != TokenKind::Word) return false;
  if (asciiUpper(token.value) != "VARIADIC") return false;
  if (next.kind == TokenKind::End) return false;
  if (next.kind == TokenKind::Symbol && (next.value == ")" || next.value == ",")) return false;
  return true;
}

} // namespace quesail::sql::compiler
