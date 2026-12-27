#include "sqlserver_partition_ddl.hpp"
#include "parser.hpp"

#include <set>
#include <unordered_set>

namespace quesail::sql::compiler {
using PartitionAction = SqlServerPartitionAction;

bool sqlServerPartitionSchemeAction(SqlServerPartitionAction action) {
  return action == PartitionAction::CreateScheme || action == PartitionAction::NextUsed ||
         action == PartitionAction::DropScheme;
}

ExprId Parser::sqlServerPartitionValue() {
  const auto begin = current().range.begin;
  QualifiedName name;
  if (current().kind != TokenKind::Symbol) {
    name.push_back(namePart());
    expect(".");
  }
  if (current().kind != TokenKind::Symbol || asciiUpper(current().value) != "$PARTITION")
    fail("expected the SQL Server $PARTITION qualifier");
  take();
  expect(".");
  if (completionNameAhead()) nameCompletionProbe_->sqlServerPartitionObject = CatalogObjectKind::PartitionFunction;
  name.push_back(namePart());
  expect("(");
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return node(ExprKind::SqlServerPartitionValue, {begin, previous().range.end}, {}, std::move(name), {value});
}

void Parser::sqlServerTablePlacement(ModelDdl &ddl) {
  auto &placement = ddl.sqlServerTablePlacement.emplace();
  placement.origin.begin = current().range.begin;
  expect("ON");
  if (completionNameAhead()) nameCompletionProbe_->sqlServerPartitionObject = CatalogObjectKind::PartitionScheme;
  if (current().kind == TokenKind::String) {
    placement.dataSpace = take().value;
  } else placement.dataSpace = canon(namePart());
  if (eat("(")) {
    if (completionNameAhead()) {
      auto &columns = nameCompletionProbe_->partitionKeyColumns.emplace();
      for (const auto &column : ddl.definitions)
        columns.push_back(column.name);
    }
    placement.partitionColumn = canon(namePart());
    expect(")");
  }
  placement.origin.end = previous().range.end;
}

ModelStatement Parser::sqlServerPartitionDdl() {
  const auto partKind = at("CREATE") ? cst::SyntaxKind::CreateClause
                      : at("ALTER")  ? cst::SyntaxKind::AlterClause
                                     : cst::SyntaxKind::DropClause;
  CstSpanGuard stmtGuard(*this, partKind, current().range.begin);
  const auto begin = current().range.begin;
  const bool create = eat("CREATE");
  const bool alter = !create && eat("ALTER");
  if (!create && !alter) expect("DROP");
  expect("PARTITION");
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  suggest({"FUNCTION", "SCHEME"});
  const bool scheme = eat("SCHEME");
  if (!scheme) expect("FUNCTION");
  auto spec = std::make_shared<ModelSqlServerPartition>();
  if (!create && completionNameAhead())
    nameCompletionProbe_->sqlServerPartitionObject = scheme ? CatalogObjectKind::PartitionScheme
                                                            : CatalogObjectKind::PartitionFunction;
  const auto rawName = namePart();
  spec->name = canon(rawName);
  spec->nameOrigin = rawName.range;
  const auto filegroup = [&] {
    if (current().kind != TokenKind::String) return namePart();
    const auto token = take();
    if (token.value.empty())
      fail("partition filegroup name cannot be empty");
    return NamePart{token.value, true, token.range};
  };
  const auto boundary = [&] {
    syntaxNode();
    const auto expr = expression();
    requireScalar(expr);
    spec->boundaries.push_back(expr);
  };
  if (create && !scheme) {
    spec->action = PartitionAction::CreateFunction;
    expect("(");
    spec->parameterType = typeSpec();
    if (eat("COLLATE")) spec->collation = canon(namePart());
    expect(")");
    expect("AS");
    expect("RANGE");
    suggest({"LEFT", "RIGHT", "FOR VALUES"});
    if (eat("LEFT")) spec->rangeRight = false;
    else if (eat("RIGHT")) spec->rangeRight = true;
    expect("FOR");
    expect("VALUES");
    expect("(");
    if (!eat(")")) {
      do {
        if (spec->boundaries.size() >= 14999 ||
            spec->boundaries.size() >= context_.options.limits.columnsPerQuery)
          fail("partition function has too many boundary values", DiagnosticCode::ResourceLimit);
        boundary();
      } while (eat(","));
      expect(")");
    }
  } else if (create) {
    spec->action = PartitionAction::CreateScheme;
    expect("AS");
    expect("PARTITION");
    if (completionNameAhead()) nameCompletionProbe_->sqlServerPartitionObject = CatalogObjectKind::PartitionFunction;
    spec->function = canon(namePart());
    suggest({"ALL TO", "TO"});
    spec->allFilegroups = eat("ALL");
    expect("TO");
    expect("(");
    do {
      syntaxNode();
      if (spec->filegroups.size() >= context_.options.limits.columnsPerQuery)
        fail("partition scheme filegroup list exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      spec->filegroups.push_back(canon(filegroup()));
    } while (eat(","));
    expect(")");
  } else if (alter && !scheme) {
    expect("(");
    expect(")");
    suggest({"SPLIT RANGE", "MERGE RANGE"});
    spec->action = eat("SPLIT") ? PartitionAction::SplitFunction : PartitionAction::MergeFunction;
    if (spec->action == PartitionAction::MergeFunction) expect("MERGE");
    expect("RANGE");
    expect("(");
    boundary();
    expect(")");
  } else if (alter) {
    spec->action = PartitionAction::NextUsed;
    expect("NEXT");
    expect("USED");
    if ((nameToken() && !at("GO")) || current().kind == TokenKind::String) spec->filegroups.push_back(canon(filegroup()));
  } else {
    spec->action = scheme ? PartitionAction::DropScheme : PartitionAction::DropFunction;
  }
  spec->origin = {begin, previous().range.end};
  ModelStatement statement;
  statement.kind = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  statement.mutExt().sqlServerPartitionDdl = std::move(spec);
  return statement;
}

std::optional<Diagnostic> validateSqlServerPartitionExpression(Compilation &c, const ModelStatement &query, ExprId root) {
  std::vector<ExprId> pending{root};
  std::unordered_set<ExprId> seen;
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || !seen.insert(id).second) continue;
    const auto &expression = query.expressions.at(id);
    if (expression.query || expression.kind == ExprKind::Window)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, expression.origin,
                        "SQL Server partition expressions cannot contain a subquery or window expression"};
    if (expression.kind == ExprKind::Name && !expression.localSymbol && !expression.sqlServerOrEmpty().scalar)
      return Diagnostic{DiagnosticCode::UnknownColumn, expression.origin,
                        "SQL Server partition expressions have no row column scope"};
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return {};
}

void validateSqlServerPartitionDdl(Compilation &c, const ModelStatement &query) {
  const auto &spec = *query.ext().sqlServerPartitionDdl;
  if (spec.action == PartitionAction::CreateFunction && spec.parameterType) {
    const auto &type = *spec.parameterType;
    const auto name = asciiUpper(type.name.back());
    if (name == "TEXT" || name == "NTEXT" || name == "IMAGE" || name == "XML" ||
        name == "TIMESTAMP" || name == "ROWVERSION" || type.arrayDimensions ||
        (!type.arguments.empty() && asciiUpper(type.arguments.front().value) == "MAX"))
      c.report(DiagnosticCode::InvalidQueryShape, type.origin,
               "this SQL Server type is not available for partition functions");
  }
  if (spec.action == PartitionAction::CreateScheme && spec.allFilegroups && spec.filegroups.size() != 1)
    c.report(DiagnosticCode::InvalidQueryShape, spec.origin, "ALL TO requires exactly one destination filegroup");
  std::set<std::pair<ExprKind, std::string>> constants;
  for (const auto root : spec.boundaries) {
    const auto &initial = query.expressions.at(root);
    if (initial.kind == ExprKind::String || initial.kind == ExprKind::Number || initial.kind == ExprKind::Null) {
      if (!constants.emplace(initial.kind, initial.value).second)
        c.report(DiagnosticCode::InvalidQueryShape, initial.origin, "duplicate SQL Server partition boundary");
    }
    if (const auto error = validateSqlServerPartitionExpression(c, query, root))
      c.report(error->code, error->range, error->message);
  }
}
} // namespace quesail::sql::compiler
