#include "frontends.hpp"

#include <algorithm>
#include <set>

namespace quesail::sql::compiler {

std::optional<Statement> VoltDbParser::dialectStatement() {
  if (at("CREATE") && at("STREAM", 1)) return streamStatement(false);
  if (at("DROP") && at("STREAM", 1)) return streamStatement(true);
  if (at("PARTITION") && at("TABLE", 1)) return partitionStatement();
  return {};
}

bool VoltDbParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.temporary || ddl.unlogged || ddl.orReplace || ddl.name.size() != 1)
    fail("VoltDB CREATE TABLE requires a managed, unqualified table name");
  auto &spec = ddl.voltDbTable.emplace();
  const auto begin = ddl.name.front().range.begin;
  if (at("EXPORT") || at("MIGRATE")) spec.route = route(false);
  tableDefinition(ddl, false);
  if (at("USING") && at("TTL", 1)) spec.ttl = ttl();
  spec.origin = {begin, previous().range.end};
  return true;
}

bool VoltDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (!(at("ADD") && at("USING", 1) && at("TTL", 2)) && !(at("DROP") && at("TTL", 1)))
    return false;
  auto &spec = ddl.voltDbTable.emplace();
  const auto begin = current().range.begin;
  CstSpanGuard actGuard(*this, cst::SyntaxKind::AlterAction, begin);
  if (eat("ADD")) spec.ttl = ttl();
  else {
    expect("DROP");
    expect("TTL");
    spec.dropTtl = true;
  }
  spec.origin = {begin, previous().range.end};
  return true;
}

Statement VoltDbParser::streamStatement(bool drop) {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
  Statement statement;
  statement.kind = drop ? StatementKind::Drop : StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  const auto begin = take().range.begin;
  expect("STREAM");
  auto &spec = ddl.voltDbTable.emplace();
  spec.stream = true;
  ddl.name.push_back(namePart());
  if (drop) {
    ifExists(ddl);
  } else {
    for (int i = 0; i < 2; ++i) {
      if (!spec.partition && at("PARTITION")) partitionColumn(spec);
      else if (!spec.route && at("EXPORT")) spec.route = route(true);
      else break;
    }
    tableDefinition(ddl, true);
  }
  spec.origin = {begin, previous().range.end};
  return statement;
}

Statement VoltDbParser::partitionStatement() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
  Statement statement;
  statement.kind = StatementKind::Alter;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  const auto begin = take().range.begin;
  expect("TABLE");
  ddl.name.push_back(namePart());
  auto &spec = ddl.voltDbTable.emplace();
  expect("ON");
  expect("COLUMN");
  spec.partition = namePart();
  spec.partitionOrigin = spec.partition->range;
  spec.origin = {begin, previous().range.end};
  return statement;
}

void VoltDbParser::partitionColumn(BasicVoltTable<NamePart> &spec) {
  CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
  expect("PARTITION");
  expect("ON");
  expect("COLUMN");
  spec.partition = namePart();
  spec.partitionOrigin = spec.partition->range;
}

void VoltDbParser::tableDefinition(DdlSyntax &ddl, bool stream) {
  expect("(");
  do {
    if (ddl.definitions.size() + ddl.constraints.size() >=
        std::min<std::size_t>(1024, context_.options.limits.columnsPerQuery))
      fail("VoltDB table column or constraint count exceeds the supported range", DiagnosticCode::ResourceLimit);
    if (at("ASSUMEUNIQUE") || (at("CONSTRAINT") && at("ASSUMEUNIQUE", 2))) {
      BasicConstraint<NamePart, QualifiedName> key;
      key.origin.begin = current().range.begin;
      if (eat("CONSTRAINT")) key.name = namePart();
      expect("ASSUMEUNIQUE");
      key.kind = ConstraintKind::Unique;
      key.voltAssumeUnique = key.notEnforced = true;
      columnList(key.columns);
      key.origin.end = previous().range.end;
      ddl.constraints.push_back(std::move(key));
    } else if (constraintStart()) {
      ddl.constraints.push_back(constraintSpec());
    } else {
      ddl.definitions.push_back(columnSpec());
    }
  } while (eat(","));
  expect(")");
  if (ddl.definitions.empty()) fail("VoltDB definitions require at least one column");
  const auto checkConstraints = [&](auto &constraints) {
    for (auto &constraint : constraints) {
      if (constraint.kind == ConstraintKind::ForeignKey)
        fail("VoltDB tables do not support FOREIGN KEY constraints");
      if (constraint.kind == ConstraintKind::Check) constraint.notEnforced = true;
    }
  };
  checkConstraints(ddl.constraints);
  for (auto &column : ddl.definitions) checkConstraints(column.constraints);
  if (stream && (!ddl.constraints.empty() || std::any_of(ddl.definitions.begin(), ddl.definitions.end(),
      [](const auto &column) { return !column.constraints.empty(); })))
    fail("VoltDB streams cannot declare keys or other table constraints");
}

bool VoltDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("ASSUMEUNIQUE")) return false;
  if (cstRecorder_ && previous().range.end > previous().range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
  auto &key = column.constraints.emplace_back();
  key.kind = ConstraintKind::Unique;
  key.voltAssumeUnique = key.notEnforced = true;
  key.origin = previous().range;
  return true;
}

bool VoltDbParser::nameToken() const {
  return current().kind != TokenKind::Identifier && Parser::nameToken();
}

bool VoltDbParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = asciiUpper(astIdent(type.name.front().identifier));
  if (name != "VARCHAR" && name != "VARBINARY" && name != "GEOGRAPHY") return false;
  expect("(");
  const auto length = ddlUnsignedInteger();
  type.arguments.push_back({TokenKind::Number, std::to_string(length)});
  if (name == "VARCHAR" && eat("BYTES")) type.lengthSemantics = "BYTE";
  expect(")");
  if (cstRecorder_ && previous().range.end > type.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {type.origin.begin, previous().range.end});
  return true;
}

BasicVoltRoute<NamePart> VoltDbParser::route(bool stream) {
  BasicVoltRoute<NamePart> route;
  const auto begin = current().range.begin;
  CstSpanGuard routeGuard(*this, cst::SyntaxKind::OptionClause, begin);
  route.migrate = eat("MIGRATE");
  if (!route.migrate) expect("EXPORT");
  expect("TO");
  route.topic = eat("TOPIC");
  if (route.topic && context_.options.nativeProductVersion && context_.options.nativeProductVersion->major < 11)
    fail("VoltDB topic export and migration require version 11 or later", DiagnosticCode::UnsupportedVersion);
  if (!route.topic) expect("TARGET");
  route.target = namePart();
  if (!stream && !route.migrate && eat("ON")) {
    std::set<VoltExportEvent> seen;
    do {
      VoltExportEvent event;
      if (eat("INSERT")) event = VoltExportEvent::Insert;
      else if (eat("DELETE")) event = VoltExportEvent::Delete;
      else if (eat("UPDATE_OLD")) event = VoltExportEvent::UpdateOld;
      else {
        expect("UPDATE_NEW");
        event = VoltExportEvent::UpdateNew;
      }
      if (!seen.insert(event).second) fail("duplicate VoltDB export event");
      route.events.push_back(event);
    } while (eat(","));
  }
  if (route.topic && eat("WITH")) {
    if (eat("KEY")) columnList(route.key);
    if (eat("VALUE")) columnList(route.value);
    if (route.key.empty() && route.value.empty()) fail("VoltDB topic WITH requires KEY or VALUE");
  }
  route.origin = {begin, previous().range.end};
  return route;
}

BasicVoltTtl<NamePart> VoltDbParser::ttl() {
  const auto begin = current().range.begin;
  CstSpanGuard ttlGuard(*this, cst::SyntaxKind::OptionClause, begin);
  expect("USING");
  expect("TTL");
  BasicVoltTtl<NamePart> spec;
  spec.value = ddlUnsignedInteger();
  if (eat("MINUTES")) spec.unit = IntervalUnit::Minute;
  else if (eat("HOURS")) spec.unit = IntervalUnit::Hour;
  else if (eat("DAYS")) spec.unit = IntervalUnit::Day;
  else eat("SECONDS");
  expect("ON");
  expect("COLUMN");
  spec.column = namePart();
  if (eat("BATCH_SIZE")) spec.batchSize = ddlUnsignedInteger();
  if (eat("MAX_FREQUENCY")) spec.maxFrequency = ddlUnsignedInteger();
  spec.origin = {begin, previous().range.end};
  return spec;
}

ExprId VoltDbParser::specializedValue() {
  if (!at("NOW") || at("(", 1)) return 0;
  const auto value = take();
  if (cstRecorder_ && value.range.end > value.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, value.range);
  Expr expr;
  expr.kind = ExprKind::Call;
  expr.range = value.range;
  expr.name.push_back({astIntern("NOW"), false, value.range});
  return node(std::move(expr));
}

void VoltDbParser::pagination(SelectStatement &query) { limitOffset(query, false, true); }

} // namespace quesail::sql::compiler
