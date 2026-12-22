#include "frontends.hpp"
#include "../dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
Parser::DmlGrammar OpenGaussParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.openGaussDuplicateKey = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussDuplicateKey) ==
                                 FeatureStatus::Available;
  grammar.conflict = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussOnConflict) ==
                     FeatureStatus::Available;
  return grammar;
}

std::optional<Statement> OpenGaussParser::dialectStatement() {
  if (!cstRecorder_) {
    if (at("DECLARE")) return DialectAstParser::parseRoutineBlock(*this, false);
    if (at("BEGIN") && !at("TRANSACTION", 1) && !at("WORK", 1) && !at("ISOLATION", 1) &&
        !at("READ", 1) && !at("DEFERRABLE", 1) && !at("NOT", 1) && !at(";", 1) &&
        cursor_ + 1 < tokens_.size()) {
      return DialectAstParser::parseRoutineBlock(*this, false);
    }
  }
  if (at("ANALYZE") || at("ANALYSE")) return DialectAstParser::parseMaintenance(*this);
  if ((at("SET") && at("CURRENT_SCHEMA", 1)) || (at("PREPARE") && at("TRANSACTION", 1)) ||
      (at("SET") && cursor_ + 1 < tokens_.size() &&
       (tokens_[cursor_ + 1].kind == TokenKind::Variable || at("@", 1))))
    return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("TRIGGER", 1)) return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("ROLE", 1) ||
       (at("ROW", 1) && at("LEVEL", 2) && at("SECURITY", 3) && at("POLICY", 4))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("GRANT") || at("REVOKE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("CLIENT_MASTER_KEY", i) || at("COLUMN_ENCRYPTION_KEY", i))
        return DialectAstParser::parseGrantRevoke(*this);
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("PROCEDURE", off) || at("FUNCTION", off) || at("PACKAGE", off)) {
      if (alter) return DialectAstParser::parseAdminDdl(*this);
      return DialectAstParser::parseRoutineBlock(*this, at("PACKAGE", off));
    }
    if (create && at("TYPE", off)) return DialectAstParser::parseAdminDdl(*this);
    if (create) {
      std::size_t tOff = off;
      while (at("TEMP", tOff) || at("TEMPORARY", tOff) || at("LOCAL", tOff) || at("GLOBAL", tOff) || at("UNLOGGED", tOff)) ++tOff;
      if (at("TABLE", tOff)) {
        for (std::size_t i = tOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
          if (at("SUBPARTITION", i) ||
              ((at("REPLACE", i) || at("IGNORE", i)) && at("AS", i + 1) && at("SELECT", i + 2)) ||
              (at("COMMENT", i) && cursor_ + i + 1 < tokens_.size() &&
               (tokens_[cursor_ + i + 1].kind == TokenKind::String ||
                (at("=", i + 1) && cursor_ + i + 2 < tokens_.size() &&
                 tokens_[cursor_ + i + 2].kind == TokenKind::String))))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
    if (create || alter) {
      std::size_t vOff = off;
      while (at("TEMP", vOff) || at("TEMPORARY", vOff)) ++vOff;
      if (create && at("VIEW", vOff)) {
        for (std::size_t i = vOff + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
          if (at("WITH", i) && at("(", i + 1)) return DialectAstParser::parseAdminDdl(*this);
      }
      for (std::size_t i = off; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i) {
        if (at("DEFINER", i) || (at("SQL", i) && at("SECURITY", i + 1))) {
          for (std::size_t j = i; cursor_ + j < tokens_.size() && !at(";", j) && !at("AS", j); ++j)
            if (at("VIEW", j)) return DialectAstParser::parseAdminDdl(*this);
          break;
        }
      }
    }
    if (alter && at("INDEX", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("SET", i) && at("(", i + 1)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (alter && at("VIEW", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("AS", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && (at("INDEX", 1) || (at("UNIQUE", 1) && at("INDEX", 2)))) {
      bool seenCloseParen = false;
      for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at(")", i)) seenCloseParen = true;
        if (at("COMMENT", i) && tokens_[cursor_ + i + 1].kind == TokenKind::String)
          return DialectAstParser::parseAdminDdl(*this);
        if (seenCloseParen && at("USING", i) &&
            (at("UBTREE", i + 1) || at("BTREE", i + 1) || at("HASH", i + 1) ||
             at("GIST", i + 1) || at("GIN", i + 1) || at("PSORT", i + 1) ||
             at("CBTREE", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  return PostgreSQLParser::dialectStatement();
}

bool OpenGaussParser::alterDialectDdl(Statement &s, DdlSyntax &d) {
  if (d.object != ObjectKind::Table) return false;
  bool addConstraintUsingIndex = false;
  if (at("ADD") && at("CONSTRAINT", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("USING", i) && (at("INDEX", i + 1) || at("UBTREE", i + 1) || at("BTREE", i + 1) ||
                             at("HASH", i + 1) || at("GIST", i + 1) || at("GIN", i + 1) ||
                             at("PSORT", i + 1) || at("CBTREE", i + 1))) {
        addConstraintUsingIndex = true;
        break;
      }
    }
  }
  bool clusterOn = at("CLUSTER") && at("ON", 1);
  if (!clusterOn) {
    for (std::size_t i = 0; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if (at(",", i) && at("CLUSTER", i + 1) && at("ON", i + 2)) { clusterOn = true; break; }
    }
  }
  bool bModeAction = false;
  for (std::size_t i = 0; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
    if (at("AFTER", i) || at("AUTO_INCREMENT", i) ||
        (at("COMMENT", i) && cursor_ + i + 1 < tokens_.size() &&
         (tokens_[cursor_ + i + 1].kind == TokenKind::String || at("=", i + 1)))) {
      bModeAction = true;
      break;
    }
  }
  const bool partAction =
      addConstraintUsingIndex ||
      clusterOn ||
      bModeAction ||
      at("COMMENT") ||
      at("CHANGE") ||
      (at(",") && at("CHANGE", 1)) ||
      (at("MERGE") && at("PARTITIONS", 1)) ||
      (at("RENAME") && at("PARTITION", 1)) ||
      at("MODIFY") ||
      ((at("SPLIT") || at("ADD") || at("DROP") || at("EXCHANGE") || at("TRUNCATE")) &&
       at("PARTITION", 1));
  if (!partAction) return false;
  DialectAstParser::parseAlterDialectDdl(*this, s, d);
  return true;
}

ExprId OpenGaussParser::specializedValue() {
  if (at("COLLATION") && at("FOR", 1) && at("(", 2)) {
    const auto tok = take();
    expect("FOR");
    expect("(");
    const auto arg = expression();
    expect(")");
    return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{context_.ast.intern("COLLATION FOR"), false, tok.range}}, {arg}});
  }
  if (at("CURSOR") && at("(", 1)) {
    const auto begin = take().range.begin;
    expect("(");
    const auto q = nestedQuery();
    expect(")");
    Expr sub{ExprKind::Subquery, {begin, previous().range.end}, {}, {}, {}};
    sub.query = q;
    return node(std::move(sub));
  }
  if (at("@@")) {
    const auto begin = take().range.begin;
    const auto op = expression(100);
    return node({ExprKind::Unary, {begin, previous().range.end}, "@@", {}, {op}});
  }
  if (at("TIMESTAMPDIFF") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (current().kind == TokenKind::Word) {
      const auto unit = asciiUpper(current().value);
      const bool isUnit =
          unit == "YEAR" || unit == "QUARTER" || unit == "MONTH" || unit == "WEEK" ||
          unit == "DAY" || unit == "HOUR" || unit == "MINUTE" || unit == "SECOND" ||
          unit == "MICROSECOND" || unit.rfind("SQL_TSI_", 0) == 0;
      if (isUnit && at(",", 1)) {
        const auto unitTok = take();
        args.push_back(node({ExprKind::String, unitTok.range, unit, {}, {}}));
      } else {
        args.push_back(expression());
      }
    } else {
      args.push_back(expression());
    }
    while (eat(",")) args.push_back(expression());
    expect(")");
    return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{context_.ast.intern("TIMESTAMPDIFF"), false, tok.range}}, std::move(args)});
  }
  return PostgreSQLParser::specializedValue();
}

bool OpenGaussParser::customTableOption(DdlSyntax &d) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if (eat("DISTRIBUTE")) {
    expect("BY");
    if (eat("REPLICATION") || eat("ROUNDROBIN")) return true;
    if (eat("HASH")) {
      skipBalancedParens();
      return true;
    }
    if (eat("RANGE") || eat("LIST")) {
      skipBalancedParens();
      if (at("(")) skipBalancedParens();
      return true;
    }
    fail("expected HASH, REPLICATION, ROUNDROBIN, RANGE, or LIST after DISTRIBUTE BY");
  }
  if (at("TO") && (at("GROUP", 1) || at("NODE", 1))) {
    take();
    if (eat("GROUP")) {
      (void)namePart();
      return true;
    }
    expect("NODE");
    skipBalancedParens();
    return true;
  }
  if (eat("COMPRESS") || eat("NOCOMPRESS")) return true;
  if (eat("ORIENTATION")) {
    eat("=");
    if (!eat("ROW")) expect("COLUMN");
    return true;
  }
  return PostgreSQLParser::customTableOption(d);
}

bool OpenGaussParser::customTableElement(DdlSyntax &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if ((at("CONSTRAINT") && at("UNIQUE", 2) && (at("INDEX", 3) || at("KEY", 3))) ||
      (at("UNIQUE") && (at("INDEX", 1) || at("KEY", 1)))) {
    if (eat("CONSTRAINT")) (void)namePart();
    expect("UNIQUE");
    if (!eat("INDEX")) expect("KEY");
    if (eat("USING")) (void)namePart();
    skipBalancedParens();
    while (true) {
      if (eat("WITH")) {
        skipBalancedParens();
      } else if (at("USING") && at("INDEX", 1) && at("TABLESPACE", 2)) {
        take(); take(); take();
        (void)namePart();
      } else if (eat("TABLESPACE")) {
        (void)namePart();
      } else {
        break;
      }
    }
    return true;
  }
  if (!eat("LIKE")) return false;
  (void)referencedName(NameCompletionKind::Table);
  while (eat("INCLUDING") || eat("EXCLUDING")) {
    if (eat("DEFAULTS") || eat("CONSTRAINTS") || eat("INDEXES") || eat("STORAGE") ||
        eat("COMMENTS") || eat("PARTITION") || eat("RELOPTIONS") || eat("DISTRIBUTION") ||
        eat("GENERATED") || eat("IDENTITY") || eat("STATISTICS") || eat("ALL"))
      continue;
    (void)namePart();
  }
  return true;
}

std::pair<std::string, int> OpenGaussParser::binaryOperator() const {
  if (at("~>~") || at("~>=~") || at("~<~") || at("~<=~") || at("<->")) return {current().value, 70};
  return PostgreSQLParser::binaryOperator();
}

bool OpenGaussParser::customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique)
    return false;
  if (!at("(")) return false;
  expect("(");
  do {
    constraint.columns.push_back(namePart());
    (void)(eat("ASC") || eat("DESC"));
    if (eat("NULLS")) {
      if (!eat("FIRST")) expect("LAST");
    }
  } while (eat(","));
  expect(")");
  return true;
}
} // namespace quesail::sql::compiler
