#include "sqlserver_table_switch.hpp"
#include "sqlserver_partition_ddl.hpp"
#include "parser.hpp"

#include <charconv>

namespace quesail::sql::compiler {
void Parser::sqlServerTableSwitch(ModelDdl &ddl) {
  if (ddl.name.size() > 3) fail("SWITCH source accepts up to three name components");
  auto action = std::make_shared<BasicSqlServerTableSwitch<std::vector<std::string>>>();
  action->origin.begin = current().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto partition = [&]() -> ExprId {
    if (!eat("PARTITION")) return 0;
    if (completionNameAhead()) nameCompletionProbe_->sqlServerIndexPartitionExpression = true;
    const auto id = expression();
    requireScalar(id);
    return id;
  };
  expect("SWITCH");
  suggest({"TO", "PARTITION"});
  action->sourcePartition = partition();
  suggest({"TO"});
  expect("TO");
  action->targetOrigin.begin = current().range.begin;
  action->target = canon(referencedName(NameCompletionKind::Table));
  action->targetOrigin.end = previous().range.end;
  if (action->target.size() > 3) fail("SWITCH destination accepts up to three name components");
  suggest({"PARTITION", "WITH"});
  action->targetPartition = partition();
  suggest({"WITH"});
  if (eat("WITH")) {
    if (!context_.options.sqlServerAtLeast(12))
      fail("partition switch lock options require SQL Server 2014 or later", DiagnosticCode::UnsupportedVersion);
    expect("(");
    action->wait = sqlServerLowPriorityWait();
    expect(")");
  }
  action->origin.end = previous().range.end;
  ddl.sqlServerTableSwitch = std::move(action);
}

void validateSqlServerSwitchTables(Compilation &c, const ModelStatement &query,
                                   SourceRange sourceOrigin, const CatalogSnapshot *catalog) {
  if (!catalog || !catalog->current()) return;
  const auto &ddl = *query.ddl;
  const auto &action = *ddl.sqlServerTableSwitch;
  const auto check = [&](const std::vector<std::string> &name, SourceRange origin) {
    auto table = catalog->findTable(query.context, name);
    if (!table && catalog->tableLookupComplete(query.context, name))
      c.report(DiagnosticCode::UnknownTable, origin, "SWITCH table does not exist");
    if (table && table->kindKnown && table->kind != ObjectKind::Table)
      c.report(DiagnosticCode::InvalidQueryShape, origin, "SWITCH requires a base table");
    return table;
  };
  const auto from = check(ddl.name, sourceOrigin);
  const auto to = check(action.target, action.targetOrigin);
  const auto requirePartitionNumber = [&](const auto &table, ExprId number, SourceRange origin) {
    if (!number && table && table->sqlServerPartitionScheme && !table->sqlServerPartitionScheme->empty())
      c.report(DiagnosticCode::InvalidQueryShape, origin, "SWITCH requires a partition number for a known partitioned table");
  };
  requirePartitionNumber(from, action.sourcePartition, sourceOrigin);
  requirePartitionNumber(to, action.targetPartition, action.targetOrigin);
  if (from && to && from->arityKnown && to->arityKnown && from->columns.size() != to->columns.size())
    c.report(DiagnosticCode::InvalidQueryShape, action.targetOrigin,
             "SWITCH source and destination must have the same number of columns");
}

void validateSqlServerSwitchPartitions(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->sqlServerTableSwitch) continue;
    const auto &action = *query.ddl->sqlServerTableSwitch;
    for (const auto id : {action.sourcePartition, action.targetPartition}) {
      if (!id) continue;
      const auto &partition = query.expressions.at(id);
      if (const auto error = validateSqlServerPartitionExpression(c, query, id)) {
        c.report(error->code, error->range, error->message);
        continue;
      }
      if (partition.type != ValueType::Integer && partition.type != ValueType::Unknown) {
        c.report(DiagnosticCode::InvalidQueryShape, partition.origin, "SWITCH partition requires an integer expression");
        continue;
      }
      const auto *literal = &partition;
      bool negative = false;
      while (literal->kind == ExprKind::Unary && literal->operands.size() == 1 &&
             (literal->value == "-" || literal->value == "+")) {
        negative ^= literal->value == "-";
        literal = &query.expressions.at(literal->operands.front());
      }
      if (literal->kind == ExprKind::Number) {
        unsigned number = 0;
        const auto *end = literal->value.data() + literal->value.size();
        const auto parsed = std::from_chars(literal->value.data(), end, number);
        if (negative || parsed.ec != std::errc{} || parsed.ptr != end || number == 0 || number > 15000)
          c.report(DiagnosticCode::InvalidQueryShape, partition.origin, "SWITCH partition number must be between 1 and 15000");
      }
    }
  }
}
} // namespace quesail::sql::compiler
