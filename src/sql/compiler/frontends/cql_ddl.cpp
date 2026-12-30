#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

ModelStatement CqlParser::cqlUpdate() {
  ModelStatement s;
  s.kind = StatementKind::Update;
  CstSpanGuard updateGuard(*this, cst::SyntaxKind::UpdateClause, current().range.begin);
  expect("UPDATE");
  ModelTable target;
  target.sourceRange.begin = current().range.begin;
  namedTableReference(target, false, NameCompletionKind::Relation);
  target.sourceRange.end = previous().range.end;
  if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
  s.target = std::move(target);
  if (at("USING")) {
    const auto usingBegin = current().range.begin;
    CqlWriteOptions options;
    parseCqlUsingOptions(options);
    s.mutExt().cqlWrite = options;
    if (cstRecorder_ && previous().range.end > usingBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::CqlOptionClause, {usingBegin, previous().range.end});
  }
  expect("SET");
  {
    CstSpanGuard setGuard(*this, cst::SyntaxKind::SetClause, previous().range.begin);
    assignments(s.assignments, false, nullptr, /*updateSet=*/true);
  }
  if (eat("WHERE")) {
    const auto whereBegin = previous().range.begin;
    s.where = expression();
    requireScalar(s.where);
    if (cstRecorder_ && previous().range.end > whereBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {whereBegin, previous().range.end});
  }
  return s;
}

ModelStatement CqlParser::cqlDelete() {
  ModelStatement s;
  s.kind = StatementKind::Delete;
  CstSpanGuard deleteGuard(*this, cst::SyntaxKind::DeleteClause, current().range.begin);
  expect("DELETE");
  CqlWriteOptions options;
  if (!at("FROM")) {
    do {
      const auto colBegin = current().range.begin;
      const auto col = namePart();
      auto target = node(ExprKind::Name, col.range, {}, {col}, {});
      while (at("[") || at(".")) {
        if (eat("[")) {
          const auto key = expression();
          expect("]");
          target = node(ExprKind::Subscript, {colBegin, previous().range.end}, "[]", {}, {target, key});
        } else {
          expect(".");
          const auto field = namePart();
          const auto key = node(ExprKind::String, field.range, field.text, {}, {});
          target = node(ExprKind::Subscript, {colBegin, field.range.end}, ".", {}, {target, key});
        }
      }
      options.deleteTargets.push_back(target);
    } while (eat(","));
  }
  {
    CstSpanGuard fromGuard(*this, cst::SyntaxKind::FromClause, current().range.begin);
    expect("FROM");
    ModelTable target;
    target.sourceRange.begin = current().range.begin;
    namedTableReference(target, false, NameCompletionKind::Relation);
    target.sourceRange.end = previous().range.end;
    if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
    s.target = std::move(target);
  }
  if (at("USING")) {
    const auto usingBegin = current().range.begin;
    take();
    expect("TIMESTAMP");
    options.timestamp = integerOperand(true);
    if (cstRecorder_ && previous().range.end > usingBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::CqlOptionClause, {usingBegin, previous().range.end});
  }
  if (!options.deleteTargets.empty() || options.timestamp) s.mutExt().cqlWrite = options;
  if (eat("WHERE")) {
    const auto whereBegin = previous().range.begin;
    s.where = expression();
    requireScalar(s.where);
    if (cstRecorder_ && previous().range.end > whereBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {whereBegin, previous().range.end});
  }
  return s;
}

void CqlParser::materializedViewQueryTail(ModelDdl &ddl) {
  if (at("PRIMARY")) {
    BasicConstraint<std::string, std::vector<std::string>> pk;
    pk.kind = ConstraintKind::PrimaryKey;
    pk.origin.begin = take().range.begin;
    expect("KEY");
    customConstraintColumns(pk);
    customConstraintTail(pk);
    pk.origin.end = previous().range.end;
    ddl.constraints.push_back(std::move(pk));
  }
  (void)customTableOption(ddl);
}

ModelStatement CqlParser::functionStatement() {
  const auto begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, begin);
  ModelStatement statement;
  statement.kind = StatementKind::DialectAdminDdl;
  ModelDialectAdminDdl ast;
  ast.objectKind = DialectObjectKind::Function;
  ast.objectKeyword = "FUNCTION";
  if (eat("DROP")) {
    ast.verb = DialectDdlVerb::Drop;
    expect("FUNCTION");
    if (eat("IF")) { expect("EXISTS"); ast.ifExists = true; }
    const auto name = qualifiedName();
    if (name.size() > 2) fail("CQL function names accept only a keyspace qualifier");
    ast.nameOrigin = {name.front().range.begin, name.back().range.end};
    ast.name = canon(name);
    if (eat("(")) {
      if (!eat(")")) {
        do { (void)typeSpec(); } while (eat(","));
        expect(")");
      }
    }
    ast.origin = {begin, previous().range.end};
    statement.setExt<ModelDialectAdminDdl>(std::move(ast));
    return statement;
  }
  expect("CREATE");
  ast.verb = DialectDdlVerb::Create;
  if (eat("OR")) { expect("REPLACE"); ast.orReplace = true; }
  expect("FUNCTION");
  if (eat("IF")) {
    if (ast.orReplace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    expect("NOT");
    expect("EXISTS");
    ast.ifNotExists = true;
  }
  const auto name = qualifiedName();
  if (name.size() > 2) fail("CQL function names accept only a keyspace qualifier");
  ast.nameOrigin = {name.front().range.begin, name.back().range.end};
  ast.name = canon(name);
  expect("(");
  if (!eat(")")) {
    do {
      (void)namePart();
      (void)typeSpec();
    } while (eat(","));
    expect(")");
  }
  if (eat("CALLED")) {
    expect("ON"); expect("NULL"); expect("INPUT");
  } else if (eat("RETURNS")) {
    expect("NULL"); expect("ON"); expect("NULL"); expect("INPUT");
  } else {
    fail("expected CALLED ON NULL INPUT or RETURNS NULL ON NULL INPUT");
  }
  expect("RETURNS");
  (void)typeSpec();
  expect("LANGUAGE");
  (void)namePart();
  expect("AS");
  if (current().kind != TokenKind::String)
    fail("CQL function body must be a string literal");
  take();
  ast.origin = {begin, previous().range.end};
  statement.setExt<ModelDialectAdminDdl>(std::move(ast));
  return statement;
}

ModelStatement CqlParser::aggregateStatement() {
  const auto begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, begin);
  ModelStatement statement;
  statement.kind = StatementKind::DialectAdminDdl;
  ModelDialectAdminDdl ast;
  ast.objectKind = DialectObjectKind::Aggregate;
  ast.objectKeyword = "AGGREGATE";
  if (eat("DROP")) {
    ast.verb = DialectDdlVerb::Drop;
    expect("AGGREGATE");
    if (eat("IF")) { expect("EXISTS"); ast.ifExists = true; }
    const auto name = qualifiedName();
    if (name.size() > 2) fail("CQL aggregate names accept only a keyspace qualifier");
    ast.nameOrigin = {name.front().range.begin, name.back().range.end};
    ast.name = canon(name);
    if (eat("(")) {
      if (!eat(")")) {
        do { (void)typeSpec(); } while (eat(","));
        expect(")");
      }
    }
    ast.origin = {begin, previous().range.end};
    statement.setExt<ModelDialectAdminDdl>(std::move(ast));
    return statement;
  }
  expect("CREATE");
  ast.verb = DialectDdlVerb::Create;
  if (eat("OR")) { expect("REPLACE"); ast.orReplace = true; }
  expect("AGGREGATE");
  if (eat("IF")) {
    if (ast.orReplace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    expect("NOT");
    expect("EXISTS");
    ast.ifNotExists = true;
  }
  const auto name = qualifiedName();
  if (name.size() > 2) fail("CQL aggregate names accept only a keyspace qualifier");
  ast.nameOrigin = {name.front().range.begin, name.back().range.end};
  ast.name = canon(name);
  expect("(");
  if (!eat(")")) {
    do { (void)typeSpec(); } while (eat(","));
    expect(")");
  }
  expect("SFUNC");
  const auto sfunc = qualifiedName();
  if (sfunc.size() > 2) fail("CQL SFUNC name accepts only a keyspace qualifier");
  expect("STYPE");
  (void)typeSpec();
  if (eat("FINALFUNC")) {
    const auto ffunc = qualifiedName();
    if (ffunc.size() > 2) fail("CQL FINALFUNC name accepts only a keyspace qualifier");
  }
  if (eat("INITCOND")) {
    (void)expression();
  }
  ast.origin = {begin, previous().range.end};
  statement.setExt<ModelDialectAdminDdl>(std::move(ast));
  return statement;
}

ModelStatement CqlParser::typeStatement() {
  const auto begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectAdminDdlStatement, begin);
  ModelStatement statement;
  statement.kind = StatementKind::DialectAdminDdl;
  ModelDialectAdminDdl ast;
  ast.objectKind = DialectObjectKind::Type;
  ast.objectKeyword = "TYPE";
  if (eat("DROP")) {
    ast.verb = DialectDdlVerb::Drop;
    expect("TYPE");
    if (eat("IF")) { expect("EXISTS"); ast.ifExists = true; }
    const auto name = qualifiedName();
    if (name.size() > 2) fail("CQL type names accept only a keyspace qualifier");
    ast.nameOrigin = {name.front().range.begin, name.back().range.end};
    ast.name = canon(name);
  } else if (eat("ALTER")) {
    ast.verb = DialectDdlVerb::Alter;
    expect("TYPE");
    const auto name = qualifiedName();
    if (name.size() > 2) fail("CQL type names accept only a keyspace qualifier");
    ast.nameOrigin = {name.front().range.begin, name.back().range.end};
    ast.name = canon(name);
    if (eat("ADD")) {
      (void)namePart();
      (void)typeSpec();
    } else if (eat("RENAME")) {
      do {
        (void)namePart();
        expect("TO");
        (void)namePart();
      } while (eat("AND"));
    } else {
      fail("expected ADD or RENAME in CQL ALTER TYPE");
    }
  } else {
    expect("CREATE");
    ast.verb = DialectDdlVerb::Create;
    expect("TYPE");
    if (eat("IF")) { expect("NOT"); expect("EXISTS"); ast.ifNotExists = true; }
    const auto name = qualifiedName();
    if (name.size() > 2) fail("CQL type names accept only a keyspace qualifier");
    ast.nameOrigin = {name.front().range.begin, name.back().range.end};
    ast.name = canon(name);
    expect("(");
    do {
      (void)namePart();
      (void)typeSpec();
    } while (eat(","));
    expect(")");
  }
  ast.origin = {begin, previous().range.end};
  statement.setExt<ModelDialectAdminDdl>(std::move(ast));
  return statement;
}

ModelStatement CqlParser::batchStatement() {
  const auto begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectDmlStatement, begin);
  ModelStatement statement;
  statement.kind = StatementKind::DialectDml;
  ModelDialectDml ast;
  ast.kind = DialectDmlKind::CqlBatch;
  expect("BEGIN");
  if (eat("UNLOGGED")) {
    ast.clauses.push_back({DialectClauseKind::KeywordClause, "UNLOGGED", {}, {}, {}, previous().range});
  } else if (eat("COUNTER")) {
    ast.clauses.push_back({DialectClauseKind::KeywordClause, "COUNTER", {}, {}, {}, previous().range});
  }
  expect("BATCH");
  if (eat("USING")) {
    const auto usingBegin = previous().range.begin;
    expect("TIMESTAMP");
    (void)integerOperand(true);
    ast.clauses.push_back({DialectClauseKind::KeywordClause, "USING TIMESTAMP", {}, {}, {}, {usingBegin, previous().range.end}});
  }
  while (!at("APPLY") && current().kind != TokenKind::End) {
    while (eat(";")) {}
    if (at("APPLY") || current().kind == TokenKind::End) break;
    ModelStatement child;
    if (at("INSERT")) {
      CstSpanGuard insertGuard(*this, cst::SyntaxKind::InsertClause, current().range.begin);
      child.kind = StatementKind::Insert;
      expect("INSERT");
      expect("INTO");
      ModelTable target;
      target.sourceRange.begin = current().range.begin;
      namedTableReference(target, false, NameCompletionKind::Relation);
      target.sourceRange.end = previous().range.end;
      if (cstRecorder_ && target.sourceRange.end > target.sourceRange.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.sourceRange);
      child.target = std::move(target);
      if (at("(")) {
        CstSpanGuard colListGuard(*this, cst::SyntaxKind::InsertColumnList, current().range.begin);
        take();
        do {
          auto col = namePart();
          child.columns.push_back(canon(col));
          child.parseOrigins.ensure().columns.push_back(col.range);
        } while (eat(","));
        expect(")");
      }
      CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, current().range.begin);
      expect("VALUES");
      writeValues(child, false, false);
    } else if (at("UPDATE")) {
      child = cqlUpdate();
    } else if (at("DELETE")) {
      child = cqlDelete();
    } else {
      fail("CQL BATCH supports INSERT, UPDATE, and DELETE statements");
    }
    writeStatementTail(child);
    if (child.ext().cqlWrite) {
      const auto &w = *child.ext().cqlWrite;
      if ((w.ifNotExists || w.ifExists || w.ifCondition) && w.timestamp)
        fail("conditional CQL write cannot supply a client timestamp", DiagnosticCode::InvalidQueryShape);
    }
    eat(";");
  }
  expect("APPLY");
  expect("BATCH");
  ast.origin = {begin, previous().range.end};
  statement.setExt<ModelDialectDml>(std::move(ast));
  return statement;
}

} // namespace quesail::sql::compiler
