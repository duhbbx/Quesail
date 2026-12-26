#include "parser.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler {
void Parser::postgresCteTraversal(ModelStatement::CTE &cte) {
  const bool oracle = isDialectFamily(context_.dialect, DialectFamily::Oracle);
  const bool corePg = context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension);
  if ((!corePg && !oracle) || (!at("SEARCH") && !at("CYCLE"))) return;
  if (corePg && !context_.options.postgresAtLeast(14))
    fail("recursive CTE SEARCH and CYCLE require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
  const auto canon = [&](const NamePart &p) { return canonicalIdentifier(context_.dialect, p.text, p.quoted); };
  const auto readKeys = [&](bool allowOrder = false) {
    std::vector<std::string> keys;
    do {
      if (keys.size() >= context_.options.limits.columnsPerQuery)
        fail("recursive CTE key count limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      keys.push_back(canon(namePart()));
      if (oracle && allowOrder) {
        (void)(eat("ASC") || eat("DESC"));
        if (eat("NULLS") && !eat("FIRST")) expect("LAST");
      }
    } while (eat(","));
    return keys;
  };
  if (eat("SEARCH")) {
    const auto begin = previous().range.begin;
    const auto order = eat("DEPTH") ? CteSearchOrder::DepthFirst : CteSearchOrder::BreadthFirst;
    if (order == CteSearchOrder::BreadthFirst) expect("BREADTH");
    expect("FIRST");
    expect("BY");
    auto keys = readKeys(true);
    expect("SET");
    const auto sequence = canon(namePart());
    cte.search = BasicCteSearch<std::string>{order, std::move(keys), sequence, {begin, previous().range.end}};
    if (cstRecorder_ && cte.search->origin.end > cte.search->origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::CteSearchCycleClause, cte.search->origin);
  }
  if (eat("CYCLE")) {
    const auto begin = previous().range.begin;
    auto keys = readKeys();
    expect("SET");
    const auto mark = canon(namePart());
    ExprId marked = 0, normal = 0;
    if (eat("TO")) {
      const auto constant = [&]() -> ExprId {
        if (typedLiteralAhead() || intervalAhead() || at("NULL") || at("TRUE") || at("FALSE") ||
            current().kind == TokenKind::Number || current().kind == TokenKind::String)
          return primary();
        fail("CYCLE mark values require a PostgreSQL literal constant");
      };
      marked = constant();
      expect("DEFAULT");
      normal = constant();
    }
    std::string path;
    if (eat("USING")) path = canon(namePart());
    else if (!oracle) expect("USING");
    cte.cycle = BasicCteCycle<std::string>{std::move(keys), mark, path, marked, normal, {begin, previous().range.end}};
    if (cstRecorder_ && cte.cycle->origin.end > cte.cycle->origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::CteSearchCycleClause, cte.cycle->origin);
  }
}
}
