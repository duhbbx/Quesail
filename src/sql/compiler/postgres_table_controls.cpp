#include "parser.hpp"

namespace quesail::sql::compiler {
void Parser::postgresMoveAllTables(DdlSyntax &ddl) {
  auto move = std::make_shared<BasicPgTablespaceMove<NamePart>>();
  move->origin.begin = current().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto tablespace = [&]() {
    suggest({"pg_default"});
    const auto result = namePart();
    if (at(".")) fail("tablespace names must be unqualified");
    return result;
  };
  expect("ALL");
  suggest({"IN TABLESPACE"});
  expect("IN");
  suggest({"TABLESPACE"});
  expect("TABLESPACE");
  move->from = tablespace();
  suggest({"OWNED BY", "SET TABLESPACE"});
  if (eat("OWNED")) {
    suggest({"BY"});
    expect("BY");
    do {
      syntaxNode();
      move->owners.push_back(postgresNamespaceOwner());
    } while (eat(","));
  }
  suggest({"SET TABLESPACE"});
  expect("SET");
  suggest({"TABLESPACE"});
  expect("TABLESPACE");
  move->to = tablespace();
  suggest({"NOWAIT"});
  move->nowait = eat("NOWAIT");
  move->origin.end = previous().range.end;
  if (cstRecorder_ && move->origin.end > move->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::StorageClause, move->origin);
  ddl.postgresTablespaceMove = std::move(move);
}

bool Parser::postgresTableControl(const DdlSyntax &ddl, BasicAlterAction<NamePart, QualifiedName> &action) {
  if (context_.dialect != Dialect::PostgreSQL || !usesCoreSqlGrammar(context_.options.extension))
    return false;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const bool native = context_.options.extension == SqlExtension::None;
  if (native && eat("VALIDATE")) {
    suggest({"CONSTRAINT"});
    expect("CONSTRAINT");
    action.kind = AlterKind::ValidateConstraint;
    action.name = namePart();
    return true;
  }
  if (native && (at("CLUSTER") || (at("SET") && at("WITHOUT", 1) && at("CLUSTER", 2)))) {
    action.kind = AlterKind::PostgresClusterIndex;
    if (eat("CLUSTER")) {
      suggest({"ON"});
      expect("ON");
      if (completionNameAhead()) {
        noteTableColumn(ddl.name);
        nameCompletionProbe_->kind = NameCompletionKind::PostgresTableIndexName;
      }
      action.name = namePart();
      if (at(".")) fail("a clustering index name must be unqualified");
    } else {
      expect("SET");
      expect("WITHOUT");
      expect("CLUSTER");
    }
    return true;
  }
  if (native && at("SET") && (at("LOGGED", 1) || at("UNLOGGED", 1))) {
    take();
    const bool logged = eat("LOGGED");
    if (!logged) expect("UNLOGGED");
    action.kind = logged ? AlterKind::PostgresSetLogged : AlterKind::PostgresSetUnlogged;
    return true;
  }
  if (native && !ddl.postgresForeignTable && at("SET") && (at("ACCESS", 1) || at("TABLESPACE", 1))) {
    CstSpanGuard stGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
    take();
    if (eat("ACCESS")) {
      if (!context_.options.postgresAtLeast(15))
        fail("SET ACCESS METHOD requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      suggest({"METHOD"});
      expect("METHOD");
      action.kind = AlterKind::PostgresSetAccessMethod;
      if (context_.options.postgresAtLeast(17)) suggest({"heap", "DEFAULT"});
      else suggest({"heap"});
      if (at("DEFAULT")) {
        if (!context_.options.postgresAtLeast(17))
          fail("SET ACCESS METHOD DEFAULT requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
        take();
        return true;
      }
    } else {
      expect("TABLESPACE");
      action.kind = AlterKind::PostgresSetTablespace;
      suggest({"pg_default"});
    }
    action.name = namePart();
    if (at(".")) fail("storage object names must be unqualified");
    if (action.kind == AlterKind::PostgresSetTablespace && at("NOWAIT"))
      fail("NOWAIT requires ALTER TABLE ALL IN TABLESPACE");
    return true;
  }
  if (eat("REPLICA")) {
    action.kind = AlterKind::PostgresReplicaIdentity;
    suggest({"IDENTITY"});
    expect("IDENTITY");
    suggest({"DEFAULT", "USING INDEX", "FULL", "NOTHING"});
    if (eat("DEFAULT")) action.replicaIdentity = PgReplicaIdentity::Default;
    else if (eat("FULL")) action.replicaIdentity = PgReplicaIdentity::Full;
    else if (eat("NOTHING")) action.replicaIdentity = PgReplicaIdentity::Nothing;
    else {
      expect("USING");
      suggest({"INDEX"});
      expect("INDEX");
      if (completionNameAhead()) {
        noteTableColumn(ddl.name);
        nameCompletionProbe_->kind = NameCompletionKind::PostgresTableIndexName;
      }
      action.replicaIdentity = PgReplicaIdentity::Index;
      action.name = namePart();
      if (at(".")) fail("a replica identity index name must be unqualified");
    }
    return true;
  }
  const bool enable = at("ENABLE");
  if (!enable && !at("DISABLE")) return false;
  take();
  suggest(enable ? std::initializer_list<const char *>{"TRIGGER", "RULE", "REPLICA", "ALWAYS", "ROW LEVEL SECURITY"}
                 : std::initializer_list<const char *>{"TRIGGER", "RULE", "ROW LEVEL SECURITY"});
  action.fireMode = enable ? PgTableFireMode::Origin : PgTableFireMode::Disabled;
  if (enable && eat("REPLICA")) action.fireMode = PgTableFireMode::Replica;
  else if (enable && eat("ALWAYS")) action.fireMode = PgTableFireMode::Always;
  const bool namedOnly = action.fireMode == PgTableFireMode::Replica || action.fireMode == PgTableFireMode::Always;
  if (namedOnly) suggest({"TRIGGER", "RULE"});
  if (eat("RULE")) {
    action.kind = AlterKind::PostgresRuleMode;
    action.name = namePart();
    return true;
  }
  expect("TRIGGER");
  action.kind = AlterKind::PostgresTriggerMode;
  if (!namedOnly) suggest({"ALL", "USER"});
  if (!namedOnly && eat("ALL")) action.triggerSelector = PgTriggerSelector::All;
  else if (!namedOnly && eat("USER")) action.triggerSelector = PgTriggerSelector::User;
  else {
    if (completionNameAhead()) {
      noteTableColumn(ddl.name);
      nameCompletionProbe_->kind = NameCompletionKind::PostgresTableTriggerName;
    }
    action.name = namePart();
  }
  return true;
}
} // namespace quesail::sql::compiler
