// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oracle_corpus_extensions.hpp"

#include <array>

namespace quesail::sql::compiler {
namespace {

bool isOracleConstraintStopWord(std::string_view upper) {
  static constexpr std::array<std::string_view, 27> kStopWords{
      "ENABLE", "DISABLE", "VALIDATE", "NOVALIDATE", "RELY", "NORELY",
      "DEFERRABLE", "NOT", "INITIALLY", "EXCEPTIONS", "TABLESPACE",
      "PCTFREE", "INITRANS", "STORAGE", "LOGGING", "NOLOGGING",
      "LOCAL", "GLOBAL", "COMPRESS", "NOCOMPRESS", "PARALLEL",
      "NOPARALLEL", "SORT", "NOSORT", "REVERSE", "NOREVERSE", "USING"};
  for (const auto word : kStopWords) {
    if (upper == word) return true;
  }
  return false;
}

} // namespace

void OracleCorpusExtensions::skipBalancedStorage(Parser &p) {
  Parser::CstSpanGuard stCst(p, cst::SyntaxKind::StorageClause, p.current().range.begin);
  p.expect("STORAGE");
  p.expect("(");
  int depth = 1;
  while (depth > 0 && p.current().kind != TokenKind::End) {
    if (p.at("(")) ++depth;
    else if (p.at(")")) { if (--depth == 0) break; }
    p.take();
  }
  p.expect(")");
}

bool OracleCorpusExtensions::consumeConstraintStorage(Parser &p) {
  if (!p.at("STORAGE") || !p.at("(", 1)) return false;
  if (p.context_.options.extension == SqlExtension::Dameng) {
    ModelDdl scratch;
    scratch.object = ObjectKind::Index;
    return p.customTableOption(scratch);
  }
  skipBalancedStorage(p);
  return true;
}

bool OracleCorpusExtensions::constraintTail(Parser &p, BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (p.context_.dialect != Dialect::Oracle ||
      (p.context_.options.extension != SqlExtension::None &&
       p.context_.options.extension != SqlExtension::Dameng)) return false;
  if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique &&
      constraint.kind != ConstraintKind::Check && constraint.kind != ConstraintKind::ForeignKey) return false;
  const auto consumeStates = [&] {
    const auto begin = p.current().range.begin;
    bool any = false;
    while (p.eat("ENABLE") || p.eat("DISABLE") || p.eat("VALIDATE") ||
           p.eat("NOVALIDATE") || p.eat("RELY") || p.eat("NORELY")) {
      any = true;
    }
    if (any && p.cstRecorder_)
      p.cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {begin, p.previous().range.end});
    return any;
  };
  bool consumed = consumeStates();
  if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) {
    if (p.eat("USING")) {
      Parser::CstSpanGuard cst(p, cst::SyntaxKind::DialectClause, p.previous().range.begin);
      p.expect("INDEX");
      if (p.at("(")) {
        p.syntaxNode();
        p.take();
        p.expect("CREATE");
        ModelStatement nested;
        nested.kind = StatementKind::Create;
        ModelDdl nestedDdl;
        p.createDdl(nested, nestedDdl);
        if (nestedDdl.object != ObjectKind::Index)
          p.fail("USING INDEX subquery must be a CREATE INDEX statement", DiagnosticCode::InvalidQueryShape);
        p.expect(")");
      } else if (p.current().kind == TokenKind::Identifier ||
                 (p.nameToken() && !isOracleConstraintStopWord(asciiUpper(p.current().value)))) {
        const auto indexName = p.qualifiedName();
        if (indexName.size() > 2)
          p.fail("Oracle USING INDEX name allows at most a schema qualifier");
      }
      for (;;) {
        if (p.eat("TABLESPACE")) {
          Parser::CstSpanGuard tsCst(p, cst::SyntaxKind::StorageClause, p.previous().range.begin);
          (void)p.namePart();
        } else if (consumeConstraintStorage(p)) {
        } else if (p.eat("PCTFREE") || p.eat("PCTUSED") || p.eat("INITRANS") || p.eat("MAXTRANS")) {
          (void)p.ddlUnsignedInteger();
        } else if (p.eat("LOGGING") || p.eat("NOLOGGING") || p.eat("NOCOMPRESS") ||
                   p.eat("NOPARALLEL") || p.eat("SORT") || p.eat("NOSORT") ||
                   p.eat("REVERSE") || p.eat("NOREVERSE") || p.eat("LOCAL") ||
                   p.eat("GLOBAL") || p.eat("ONLINE")) {
        } else if (p.eat("PARALLEL") || p.eat("COMPRESS")) {
          if (p.current().kind == TokenKind::Number) (void)p.ddlUnsignedInteger();
        } else break;
      }
      consumed = true;
    } else if (p.context_.options.extension == SqlExtension::Dameng && consumeConstraintStorage(p)) {
      consumed = true;
    }
  }
  if (consumeStates()) consumed = true;
  if (p.context_.options.extension == SqlExtension::Dameng &&
      (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) &&
      consumeConstraintStorage(p)) {
    consumed = true;
  }
  return consumed;
}

bool OracleCorpusExtensions::createMaterializedViewLog(Parser &p, ModelStatement &s, ModelDdl &d) {
  if (p.context_.dialect != Dialect::Oracle || p.context_.options.extension != SqlExtension::None) return false;
  if (!p.at("MATERIALIZED") || !p.at("VIEW", 1) || !p.at("LOG", 2)) return false;
  if (d.orReplace || d.unique || d.temporary || d.globalTemporary)
    p.fail("CREATE MATERIALIZED VIEW LOG does not accept OR REPLACE, UNIQUE or TEMPORARY");
  p.syntaxNode();
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::CreateClause, p.current().range.begin);
  p.expect("MATERIALIZED");
  p.expect("VIEW");
  p.expect("LOG");
  p.expect("ON");
  // Use a quiet non-relation ObjectKind so script_context_observe does not
  // overwrite the base table or invalidate earlier schema state.
  d.object = ObjectKind::Tablespace;
  setDdlName(d, p.context_.dialect, p.qualifiedName());
  if (d.name.size() > 2)
    p.fail("Oracle materialized view log target allows at most a schema qualifier");
  for (;;) {
    if (p.eat("TABLESPACE")) (void)p.namePart();
    else if (p.eat("PCTFREE") || p.eat("PCTUSED") || p.eat("INITRANS") || p.eat("MAXTRANS")) (void)p.ddlUnsignedInteger();
    else if (p.at("STORAGE") && p.at("(", 1)) skipBalancedStorage(p);
    else if (p.eat("LOGGING") || p.eat("NOLOGGING") || p.eat("CACHE") || p.eat("NOCACHE") || p.eat("NOPARALLEL")) {}
    else if (p.eat("PARALLEL")) {
      if (p.current().kind == TokenKind::Number) (void)p.ddlUnsignedInteger();
    } else break;
  }
  if (p.eat("WITH")) {
    Parser::CstSpanGuard withCst(p, cst::SyntaxKind::OptionClause, p.previous().range.begin);
    bool seenPk = false, seenRowId = false, seenSeq = false, seenObjId = false, seenScn = false, seenCols = false;
    bool parsedAny = false;
    auto parseColumns = [&] {
      if (seenCols) p.fail("duplicate column list in CREATE MATERIALIZED VIEW LOG WITH clause");
      seenCols = true;
      p.expect("(");
      do {
        p.syntaxNode();
        const auto part = p.namePart();
        d.columns.push_back(p.canon(part));
        d.parseOrigins.ensure().columns.push_back(part.range);
      } while (p.eat(","));
      p.expect(")");
      parsedAny = true;
    };
    do {
      if (p.eat("PRIMARY")) {
        p.expect("KEY");
        if (seenPk) p.fail("duplicate PRIMARY KEY in CREATE MATERIALIZED VIEW LOG");
        seenPk = true;
        parsedAny = true;
      } else if (p.eat("ROWID")) {
        if (seenRowId) p.fail("duplicate ROWID in CREATE MATERIALIZED VIEW LOG");
        seenRowId = true;
        parsedAny = true;
      } else if (p.eat("SEQUENCE")) {
        if (seenSeq) p.fail("duplicate SEQUENCE in CREATE MATERIALIZED VIEW LOG");
        seenSeq = true;
        parsedAny = true;
      } else if (p.eat("OBJECT")) {
        p.expect("ID");
        if (seenObjId) p.fail("duplicate OBJECT ID in CREATE MATERIALIZED VIEW LOG");
        seenObjId = true;
        parsedAny = true;
      } else if (p.eat("COMMIT")) {
        p.expect("SCN");
        if (seenScn) p.fail("duplicate COMMIT SCN in CREATE MATERIALIZED VIEW LOG");
        seenScn = true;
        parsedAny = true;
      } else if (p.at("(")) {
        parseColumns();
      } else {
        p.fail("expected PRIMARY KEY, ROWID, SEQUENCE, OBJECT ID, COMMIT SCN or column list in WITH clause");
      }
      if (p.at("(")) parseColumns();
    } while (p.eat(","));
    if (!parsedAny) p.fail("CREATE MATERIALIZED VIEW LOG WITH requires at least one option");
  }
  if (p.eat("INCLUDING") || p.eat("EXCLUDING")) {
    p.expect("NEW");
    p.expect("VALUES");
  }
  return true;
}

void OracleCorpusExtensions::viewHeader(Parser &p, ModelDdl &d) {
  if (p.at("NONEDITIONING")) {
    if (!p.context_.options.oracleAtLeast(12))
      p.fail("NONEDITIONING views require Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    auto view = d.oracleView ? std::make_shared<ModelOracleView>(*d.oracleView)
                             : std::make_shared<ModelOracleView>();
    view->origin.begin = p.current().range.begin;
    p.take();
    if (p.cstRecorder_) p.cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, p.previous().range);
    view->editionable = false;
    if (!p.at("VIEW")) p.fail("expected VIEW after NONEDITIONING");
    view->origin.end = p.previous().range.end;
    d.oracleView = std::move(view);
    return;
  }
  p.oracleViewHeader(d);
}

void OracleCorpusExtensions::trailingViewEditioning(Parser &p, ModelDdl &d) {
  if (d.object != ObjectKind::View || (!p.at("EDITIONING") && !p.at("NONEDITIONING"))) return;
  const bool nonEditioning = p.at("NONEDITIONING");
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::OptionClause, p.current().range.begin);
  auto view = d.oracleView ? std::make_shared<ModelOracleView>(*d.oracleView)
                           : std::make_shared<ModelOracleView>();
  if (nonEditioning) {
    if (!p.context_.options.oracleAtLeast(12))
      p.fail("NONEDITIONING views require Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    if (view->editioning)
      p.fail("EDITIONING cannot be combined with NONEDITIONING");
    p.take();
    view->editionable = false;
  } else {
    if (!p.context_.options.oracleAtLeast(11))
      p.fail("editioning views require Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    if (view->editionable == false)
      p.fail("NONEDITIONABLE cannot modify an editioning view");
    p.take();
    view->editioning = true;
    if (p.at("NONEDITIONABLE"))
      p.fail("NONEDITIONABLE cannot modify an editioning view");
  }
  view->origin.end = p.previous().range.end;
  d.oracleView = std::move(view);
}

bool OracleCorpusExtensions::columnOption(Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &) {
  if (p.context_.dialect != Dialect::Oracle ||
      (p.context_.options.extension != SqlExtension::None &&
       p.context_.options.extension != SqlExtension::Dameng)) return false;
  bool consumedState = false;
  const auto stateBegin = p.current().range.begin;
  while (p.eat("ENABLE") || p.eat("DISABLE") || p.eat("VALIDATE") ||
         p.eat("NOVALIDATE") || p.eat("RELY") || p.eat("NORELY")) {
    consumedState = true;
  }
  if (consumedState) {
    if (p.cstRecorder_) p.cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {stateBegin, p.previous().range.end});
    return true;
  }
  if (p.context_.options.extension == SqlExtension::Dameng) {
    if (!p.eat("ENCRYPT")) return false;
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::OptionClause, p.previous().range.begin);
    if (p.eat("WITH")) {
      const auto kind = p.current().kind;
      if (kind != TokenKind::Word && kind != TokenKind::Identifier && kind != TokenKind::String)
        p.fail("Dameng ENCRYPT WITH requires an algorithm name");
      p.take();
    }
    if (p.eat("BY")) {
      const auto kind = p.current().kind;
      if (kind != TokenKind::String && kind != TokenKind::Word && kind != TokenKind::Identifier)
        p.fail("Dameng ENCRYPT BY requires a key identifier or string literal");
      // Do not retain credentials in AST or diagnostics.
      p.take();
    }
    while (p.eat("MANUAL") || p.eat("AUTO") || p.eat("HASH") || p.eat("SALT") || p.at("NO")) {
      if (p.at("NO")) {
        p.take();
        if (!p.eat("HASH")) p.expect("SALT");
      }
    }
    return true;
  }
  if (p.context_.options.extension != SqlExtension::None) return false;
  if (p.eat("DECRYPT")) {
    if (p.cstRecorder_) p.cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, p.previous().range);
    return true;
  }
  if (!p.eat("ENCRYPT")) return false;
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::OptionClause, p.previous().range.begin);
  if (p.eat("USING")) {
    if (p.current().kind != TokenKind::String)
      p.fail("ENCRYPT USING requires an encryption algorithm string literal");
    p.take();
  }
  if (p.eat("IDENTIFIED")) {
    p.expect("BY");
    const auto kind = p.current().kind;
    if (kind != TokenKind::String && kind != TokenKind::Word && kind != TokenKind::Identifier)
      p.fail("ENCRYPT IDENTIFIED BY requires a key identifier or string literal");
    // Do not retain credentials in AST or diagnostics.
    p.take();
  }
  if (p.eat("NO")) {
    if (!p.eat("SALT")) p.expect("MAC");
  } else if (!p.eat("SALT")) {
    (void)p.eat("NOMAC");
  }
  return true;
}

ExprId OracleCorpusExtensions::isJsonPredicate(Parser &p, ExprId left, int minimum) {
  if (p.context_.dialect != Dialect::Oracle ||
      (p.context_.options.extension != SqlExtension::None &&
       p.context_.options.extension != SqlExtension::Dameng)) return 0;
  const auto power = p.precedence("IS");
  if (minimum > power || !p.at("IS")) return 0;
  const bool negated = p.at("NOT", 1) && p.at("JSON", 2);
  if (!negated && !p.at("JSON", 1)) return 0;
  const auto begin = p.astExpr(left).origin.begin;
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::PostgresJsonPredicateExpr, begin);
  p.take(); // IS
  if (negated) p.take(); // NOT
  p.expect("JSON");
  PostgresJsonPredicate predicate;
  predicate.negated = negated;
  bool seenFormat = false, seenMode = false, seenKeys = false;
  for (;;) {
    if (!seenFormat && p.eat("FORMAT")) {
      p.expect("JSON");
      seenFormat = true;
    } else if (!seenMode && (p.eat("STRICT") || p.eat("LAX"))) {
      seenMode = true;
    } else if ((p.at("ALLOW") || p.at("DISALLOW")) && p.at("SCALARS", 1)) {
      p.take();
      p.take();
    } else if (!seenKeys && (p.at("WITH") || p.at("WITHOUT"))) {
      const bool withUnique = p.eat("WITH");
      if (!withUnique) p.expect("WITHOUT");
      p.expect("UNIQUE");
      p.expect("KEYS");
      predicate.keys = withUnique ? PostgresJsonKeys::WithUnique : PostgresJsonKeys::WithoutUnique;
      seenKeys = true;
    } else {
      break;
    }
  }
  if (p.at("FORMAT") || p.at("STRICT") || p.at("LAX"))
    p.fail("duplicate clause in Oracle IS JSON predicate", DiagnosticCode::InvalidQueryShape);
  auto expr = makeExpr(ExprKind::PostgresJsonPredicate, {begin, p.previous().range.end},
            negated ? "IS NOT JSON" : "IS JSON", {}, {left});
  expr.postgresMut().jsonPredicate = predicate;
  return p.node(std::move(expr));
}

ExprId OracleCorpusExtensions::parseCheckExpression(Parser &p) {
  if (p.context_.dialect != Dialect::Oracle || p.context_.options.extension != SqlExtension::None)
    return p.expression();
  struct HookGuard {
    ExprId (*&slot)(Parser &, ExprId, int);
    ExprId (*previous)(Parser &, ExprId, int);
    ~HookGuard() { slot = previous; }
  } guard{p.hooks_.expr.dialectPredicate, p.hooks_.expr.dialectPredicate};
  p.hooks_.expr.dialectPredicate = &OracleCorpusExtensions::isJsonPredicate;
  return p.expression();
}

bool OracleCorpusExtensions::alterDatabase(Parser &p, ModelStatement &, ModelDdl &d) {
  if (p.context_.dialect != Dialect::Oracle || p.context_.options.extension != SqlExtension::None) return false;
  if (d.object != ObjectKind::Database) return false;
  if (p.at("ADD") && (p.at("DATAFILE", 1) || p.at("TEMPFILE", 1))) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::AlterAction, p.current().range.begin);
    p.take();
    if (!p.eat("TEMPFILE")) p.expect("DATAFILE");
    (void)p.oracleStorageFiles();
    // Use Tablespace so script_context_observe does not invalidate prior tables.
    d.object = ObjectKind::Tablespace;
    return true;
  }
  if (p.at("DICTIONARY") && p.at("ENCRYPT", 1) && p.at("CREDENTIALS", 2)) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::AlterAction, p.current().range.begin);
    p.take();
    p.take();
    p.take();
    d.object = ObjectKind::Tablespace;
    return true;
  }
  return false;
}

} // namespace quesail::sql::compiler
