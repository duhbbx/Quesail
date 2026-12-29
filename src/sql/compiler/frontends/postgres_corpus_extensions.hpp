#pragma once
#include "../parser/parser.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

// Non-owning callbacks bridging Parser's protected primitives into standalone
// PostgreSQL corpus grammar parsers without touching parser.hpp.
struct PostgresGraphTableOps {
  Compilation &context;
  const std::vector<Token> &tokens;
  std::size_t &cursor;
  std::function<bool(std::string_view, std::size_t)> at;
  std::function<bool(std::string_view)> eat;
  std::function<void(std::string_view)> expect;
  std::function<Token()> take;
  std::function<const Token &()> current;
  std::function<const Token &()> previous;
  std::function<void(const std::string &, DiagnosticCode)> fail;
  std::function<NamePart()> namePart;
  std::function<QualifiedName(NameCompletionKind)> referencedName;
  std::function<ExprId()> expression;
  std::function<void(ExprId)> requireScalar;
  std::function<ExprId(ModelExpression)> node;
  std::function<const ModelExpression &(ExprId)> expr;
  std::function<QueryId(ModelStatement &&)> storeQuery;
  std::function<RelationId(ModelStatement &, ModelRelation)> addRelation;
  std::function<std::optional<NamePart>(bool)> alias;
  std::function<void()> syntaxNode;
  cst::ParserCstEventRecorder *cstRecorder = nullptr;
};

// Returns true when tokens at [cursor, cursor+1] introduce SQL/PGQ GRAPH_TABLE(...).
bool postgresGraphTableTokenAhead(const Token &first, const Token &second);

// Parses PostgreSQL 19 SQL/PGQ GRAPH_TABLE (<graph> MATCH <pattern> [WHERE ...] COLUMNS (...)).
ModelTable parsePostgresGraphTable(PostgresGraphTableOps &ops);

// Returns true when a token immediately ends a bare PostgreSQL GROUP BY ALL clause
// (as opposed to PG14+ GROUP BY ALL <key>, ... or GROUP BY ALL GROUPING SETS (...)).
bool isPostgresGroupByAllTerminator(const Token &token);

// Returns true when an uppercased unqualified function name is a standard PostgreSQL aggregate.
bool isPostgresAggregateFunctionName(std::string_view upperName);

// Returns true if the expression tree contains an aggregate call (excluding window calls and subqueries).
bool exprContainsPostgresAggregate(const Parser &p, ExprId id, std::size_t depth = 0);

// Clones an expression subtree inside the parser's AST arena using public helpers.
ExprId clonePostgresGroupExpr(Parser &p, ExprId id, std::size_t depth = 0);

// Populates s.groupBy with cloned non-aggregate projections for PostgreSQL GROUP BY ALL.
// Returns true if `lookahead` terminates a bare GROUP BY ALL clause (so the caller should consume ALL).
bool tryPopulatePostgresGroupByAll(Parser &p, ModelStatement &s, const Token &lookahead);

// Recognizes FOLLOWS / PRECEDES trigger ordering keywords.
std::optional<TriggerOrder> parsePostgresTriggerOrderKeyword(const Token &token);

// Handles PostgreSQL GROUP BY ALL / GROUP BY DISTINCT|ALL grouping quantifier prefix.
// Returns true when bare GROUP BY ALL was consumed and handled (so groupingClause must be skipped).
bool handlePostgresGroupingQuantifier(
    Parser &p,
    Compilation &context,
    ModelStatement &s,
    const std::vector<Token> &tokens,
    std::size_t &cursor,
    const std::function<bool(std::string_view, std::size_t)> &at,
    const std::function<Token()> &take,
    const std::function<void(const std::string &, DiagnosticCode)> &fail,
    cst::ParserCstEventRecorder *cstRecorder = nullptr);

// Checks whether a token at a PostgreSQL function call argument introduces VARIADIC.
bool isPostgresVariadicArgToken(bool isPostgresFamily, const Token &token, const Token &next);

} // namespace quesail::sql::compiler
