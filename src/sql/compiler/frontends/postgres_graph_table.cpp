#include "postgres_corpus_extensions.hpp"
#include <algorithm>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

bool isUnsupportedPathQuantifier(const Token &token) {
  if (token.kind != TokenKind::Symbol) return false;
  const auto v = std::string_view(token.value);
  return v == "{" || v == "+" || v == "*" || v == "?" ||
         v == "->+" || v == "->*" || v == "->?" ||
         v == "-+" || v == "-*" || v == "-?";
}

bool isUnsupportedSearchModeAhead(const PostgresGraphTableOps &ops) {
  if (ops.at("ANY", 0) || ops.at("ALL", 0)) {
    if (ops.at("SHORTEST", 1) || ops.at("GROUPS", 1) || ops.at("PATH", 1) || ops.at("PATHS", 1))
      return true;
  }
  return ops.at("SHORTEST", 0) || ops.at("WALK", 0) || ops.at("TRAIL", 0) ||
         ops.at("ACYCLIC", 0) || ops.at("SIMPLE", 0);
}

bool edgePatternAhead(const PostgresGraphTableOps &ops) {
  if (ops.at("<-", 0) || ops.at("->", 0) || ops.at("-", 0)) return true;
  if (ops.at("<", 0) && ops.at("-", 1)) return true;
  return false;
}

} // namespace

bool postgresGraphTableTokenAhead(const Token &first, const Token &second) {
  return first.kind == TokenKind::Word && asciiUpper(first.value) == "GRAPH_TABLE" &&
         second.kind == TokenKind::Symbol && second.value == "(";
}

ModelTable parsePostgresGraphTable(PostgresGraphTableOps &ops) {
  const auto start = ops.current().range.begin;
  ops.expect("GRAPH_TABLE");
  if (!ops.context.options.postgresAtLeast(19)) {
    ops.fail("GRAPH_TABLE requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
  }
  ops.syntaxNode();
  ops.expect("(");

  // Graph name (e.g. social_graph or public.social_graph).
  (void)ops.referencedName(NameCompletionKind::Relation);

  ops.expect("MATCH");
  if (isUnsupportedSearchModeAhead(ops)) {
    ops.fail("GRAPH_TABLE path search and path mode prefixes are not supported",
             DiagnosticCode::UnsupportedSyntax);
  }

  Statement inner;
  inner.kind = StatementKind::Select;
  inner.range.begin = start;
  std::vector<ExprId> predicates;
  const std::size_t maxPatterns = std::max<std::size_t>(16, std::min<std::size_t>(128, ops.context.options.limits.columnsPerQuery));

  const auto addLabelTable = [&](QualifiedName label, std::optional<NamePart> var, SourceRange span) {
    if (inner.tables.size() >= maxPatterns) {
      ops.fail("GRAPH_TABLE pattern table limit exceeded", DiagnosticCode::ResourceLimit);
    }
    ModelTable tbl;
    setTableName(tbl, ops.context.dialect, label);
    if (var) setTableAlias(tbl, ops.context.dialect, *var);
    tbl.join = inner.tables.empty() ? JoinKind::First : JoinKind::Cross;
    tbl.sourceRange = span;
    const auto tableIndex = inner.tables.size();
    inner.tables.push_back(std::move(tbl));

    Relation leaf;
    leaf.table = tableIndex;
    leaf.join = JoinKind::First;
    leaf.range = span;
    const auto leafId = ops.addRelation(inner, std::move(leaf));
    if (inner.from == 0) {
      inner.from = leafId;
    } else {
      Relation join;
      join.left = inner.from;
      join.right = leafId;
      join.join = JoinKind::Cross;
      join.range = {start, span.end};
      inner.from = ops.addRelation(inner, std::move(join));
    }
  };

  const auto parseLabelClause = [&]() -> QualifiedName {
    QualifiedName label;
    if (ops.eat("IS")) {
      label = ops.referencedName(NameCompletionKind::Relation);
      while (ops.eat("|")) {
        (void)ops.referencedName(NameCompletionKind::Relation);
      }
    }
    return label;
  };

  const auto checkQuantifier = [&]() {
    if (isUnsupportedPathQuantifier(ops.current())) {
      ops.fail("GRAPH_TABLE quantified path patterns are not supported",
               DiagnosticCode::UnsupportedSyntax);
    }
  };

  const auto parseWherePredicate = [&]() {
    const auto whereBegin = ops.previous().range.begin;
    const auto pred = ops.expression();
    ops.requireScalar(pred);
    predicates.push_back(pred);
    if (ops.cstRecorder && ops.previous().range.end > whereBegin) {
      ops.cstRecorder->recordSpan(cst::SyntaxKind::WhereClause,
                                  {whereBegin, ops.previous().range.end});
    }
  };

  const auto parseNodePattern = [&]() {
    const auto nodeBegin = ops.current().range.begin;
    ops.expect("(");
    std::optional<NamePart> var;
    if (!ops.at("IS", 0) && !ops.at("WHERE", 0) && !ops.at(")", 0)) {
      var = ops.namePart();
    }
    auto label = parseLabelClause();
    if (ops.eat("WHERE")) {
      parseWherePredicate();
    }
    ops.expect(")");
    checkQuantifier();
    if (!label.empty()) {
      addLabelTable(std::move(label), std::move(var), {nodeBegin, ops.previous().range.end});
    }
  };

  const auto parseEdgePattern = [&]() {
    const auto edgeBegin = ops.current().range.begin;
    bool leftArrow = false;
    if (ops.eat("<-")) {
      leftArrow = true;
    } else if (ops.at("<", 0) && ops.at("-", 1)) {
      ops.take();
      ops.take();
      leftArrow = true;
    } else if (ops.eat("->")) {
      checkQuantifier();
      return;
    } else {
      ops.expect("-");
    }

    if (ops.eat("[")) {
      std::optional<NamePart> var;
      if (!ops.at("IS", 0) && !ops.at("WHERE", 0) && !ops.at("]", 0)) {
        var = ops.namePart();
      }
      auto label = parseLabelClause();
      if (ops.eat("WHERE")) {
        parseWherePredicate();
      }
      ops.expect("]");
      if (isUnsupportedPathQuantifier(ops.current())) {
        ops.fail("GRAPH_TABLE quantified path patterns are not supported",
                 DiagnosticCode::UnsupportedSyntax);
      }
      if (leftArrow) {
        ops.expect("-");
      } else if (!ops.eat("->")) {
        ops.expect("-");
      }
      checkQuantifier();
      if (!label.empty()) {
        addLabelTable(std::move(label), std::move(var), {edgeBegin, ops.previous().range.end});
      }
      return;
    }

    if (!leftArrow) ops.eat(">");
    checkQuantifier();
  };

  std::size_t patternCount = 0;
  do {
    if (++patternCount > maxPatterns) {
      ops.fail("GRAPH_TABLE pattern limit exceeded", DiagnosticCode::ResourceLimit);
    }
    if (isUnsupportedSearchModeAhead(ops)) {
      ops.fail("GRAPH_TABLE path search and path mode prefixes are not supported",
               DiagnosticCode::UnsupportedSyntax);
    }
    parseNodePattern();
    std::size_t hops = 0;
    while (edgePatternAhead(ops)) {
      if (++hops > maxPatterns) {
        ops.fail("GRAPH_TABLE hop limit exceeded", DiagnosticCode::ResourceLimit);
      }
      parseEdgePattern();
      parseNodePattern();
    }
    if (ops.eat("WHERE")) {
      parseWherePredicate();
    }
  } while (ops.eat(","));

  for (const auto pred : predicates) {
    if (!inner.where) {
      inner.where = pred;
    } else {
      const auto begin = compilationExpr(ops.context, inner.where).origin.begin;
      const auto end = compilationExpr(ops.context, pred).origin.end;
      inner.where = ops.node(makeExpr(ExprKind::Binary, {begin, end}, "AND", {}, {inner.where, pred}));
    }
  }

  ops.expect("COLUMNS");
  const auto colsBegin = ops.current().range.begin;
  ops.expect("(");
  do {
    if (inner.projections.size() >= ops.context.options.limits.columnsPerQuery) {
      ops.fail("GRAPH_TABLE column limit exceeded", DiagnosticCode::ResourceLimit);
    }
    if (ops.at("*", 0)) {
      ops.fail("GRAPH_TABLE COLUMNS (*) is not supported", DiagnosticCode::ExpectedToken);
    }
    const auto expr = ops.expression();
    ops.requireScalar(expr);
    auto colAlias = ops.alias(false);
    ModelProjection p{expr, colAlias ? canonicalIdentifier(ops.context.dialect, colAlias->text, colAlias->quoted) : std::string{}};
    if (colAlias) p.aliasOrigin = colAlias->range;
    inner.projections.push_back(std::move(p));
  } while (ops.eat(","));
  ops.expect(")");
  const auto colsEnd = ops.previous().range.end;
  if (ops.cstRecorder && colsEnd > colsBegin) {
    ops.cstRecorder->recordSpan(cst::SyntaxKind::ColumnDefList, {colsBegin, colsEnd});
  }
  inner.range.end = colsEnd;

  ops.expect(")");

  ModelTable source;
  source.query = ops.storeQuery(std::move(inner));
  source.sourceRange = {start, ops.previous().range.end};
  const auto aliasBegin = ops.current().range.begin;
  if (const auto a = ops.alias(true)) {
    setTableAlias(source, ops.context.dialect, *a);
    source.sourceRange.end = ops.previous().range.end;
    if (ops.cstRecorder && source.sourceRange.end > aliasBegin) {
      ops.cstRecorder->recordSpan(cst::SyntaxKind::TableAliasClause,
                                  {aliasBegin, source.sourceRange.end});
    }
  }
  if (ops.cstRecorder && source.sourceRange.end > source.sourceRange.begin) {
    ops.cstRecorder->recordSpan(cst::SyntaxKind::TableSourceNode, source.sourceRange);
  }
  return source;
}

} // namespace quesail::sql::compiler
