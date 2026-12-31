#include "frontends_mysql.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
Parser::DmlGrammar OpenGaussParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.openGaussDuplicateKey = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussDuplicateKey) ==
                                 FeatureStatus::Available;
  grammar.conflict = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussOnConflict) ==
                     FeatureStatus::Available;
  grammar.qualifiedAssignment = true;
  return grammar;
}

void OpenGaussParser::applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() == 1 && !type.isQuoted(0) && !type.arguments.empty() &&
      asciiUpper(type.name.front()) == "INTEGER") {
    type.name.front() = "NUMERIC";
  }
}

std::optional<ModelStatement> OpenGaussParser::dialectStatement() {
  if (true) {
    if (at("DECLARE")) return DialectAstParser::parseRoutineBlock(*this, false);
    if (at("BEGIN") && !at("TRANSACTION", 1) && !at("WORK", 1) && !at("ISOLATION", 1) &&
        !at("READ", 1) && !at("DEFERRABLE", 1) && !at("NOT", 1) && !at(";", 1) &&
        cursor_ + 1 < tokens_.size()) {
      return DialectAstParser::parseRoutineBlock(*this, false);
    }
  }
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if (at("CAST", i) && at("(", i + 1)) {
        int depth = 1;
        bool seenAs = false;
        for (std::size_t j = i + 2; depth > 0 && cursor_ + j < tokens_.size() && !at(";", j); ++j) {
          if (at("(", j)) ++depth;
          else if (at(")", j)) --depth;
          else if (depth == 1 && at("AS", j)) seenAs = true;
          else if (depth == 1 && seenAs && at(",", j))
            return DialectAstParser::parseSession(*this);
        }
      }
    }
  }
  if (at("ANALYZE") || at("ANALYSE")) return DialectAstParser::parseMaintenance(*this);
  if (at("SET") && at("NAMES", 1) && cursor_ + 2 < tokens_.size() &&
      tokens_[cursor_ + 2].kind == TokenKind::Word && !at("DEFAULT", 2))
    return DialectAstParser::parseSession(*this);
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
  if (alter && at("SCHEMA", 1)) return DialectAstParser::parseAdminDdl(*this);
  if (create && at("SCHEMA", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("CREATE", i) || at("GRANT", i) || at("AUTHORIZATION", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("DOMAIN", off)) return DialectAstParser::parseAdminDdl(*this);
    if (at("PROCEDURE", off) || at("FUNCTION", off) || at("PACKAGE", off)) {
      if (alter) return DialectAstParser::parseAdminDdl(*this);
      return DialectAstParser::parseRoutineBlock(*this, at("PACKAGE", off));
    }
    if (create && at("TYPE", off)) return DialectAstParser::parseAdminDdl(*this);
    if (create) {
      if (postgresOracleInlinePartitionAhead())
        return DialectAstParser::parseAdminDdl(*this);
      std::size_t tOff = off;
      while (at("TEMP", tOff) || at("TEMPORARY", tOff) || at("LOCAL", tOff) || at("GLOBAL", tOff) || at("UNLOGGED", tOff)) ++tOff;
      if (at("TABLE", tOff)) {
        std::size_t parenEnd = 0;
        int depth = 0;
        for (std::size_t i = tOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
          if (at("(", i)) { ++depth; }
          else if (at(")", i) && depth > 0 && --depth == 0 && parenEnd == 0) { parenEnd = i; }
          if (parenEnd > 0 && i == parenEnd + 1 && at("AS", i) &&
              (at("SELECT", i + 1) || at("WITH", i + 1) || at("VALUES", i + 1) || at("TABLE", i + 1)))
            return DialectAstParser::parseAdminDdl(*this);
          if (at("SUBPARTITION", i) ||
              ((at("REPLACE", i) || at("IGNORE", i)) && at("AS", i + 1) && at("SELECT", i + 2)) ||
              (cursor_ + i + 2 < tokens_.size() && at("UNIQUE", i) && at("(", i + 1) && at("(", i + 2)) ||
              (at("INCLUDE", i) && at("(", i + 1)) ||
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
        if (vOff > off) return DialectAstParser::parseAdminDdl(*this);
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
    if (create && at("TABLESPACE", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("MAXSIZE", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (alter && at("INDEX", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if ((at("SET", i) && at("(", i + 1)) || at("REBUILD", i) || at("UNUSABLE", i))
          return DialectAstParser::parseAdminDdl(*this);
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
        if (seenCloseParen && (at("LOCAL", i) || (at("USING", i) &&
            (at("UBTREE", i + 1) || at("BTREE", i + 1) || at("HASH", i + 1) ||
             at("GIST", i + 1) || at("GIN", i + 1) || at("PSORT", i + 1) ||
             at("CBTREE", i + 1)))))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  return PostgreSQLParser::dialectStatement();
}

bool OpenGaussParser::alterDialectDdl(ModelStatement &s, ModelDdl &d) {
  if (d.object != ObjectKind::Table) return false;
  bool addConstraintUsingIndex = false;
  if (at("ADD") && (at("CONSTRAINT", 1) || at("UNIQUE", 1) || (at("PRIMARY", 1) && at("KEY", 2)) ||
                    (at("FOREIGN", 1) && at("KEY", 2)))) {
    const bool fkNamed = at("FOREIGN", 1) || (at("CONSTRAINT", 1) && at("FOREIGN", 3));
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("USING", i) && (at("INDEX", i + 1) || at("UBTREE", i + 1) || at("BTREE", i + 1) ||
                             at("HASH", i + 1) || at("GIST", i + 1) || at("GIN", i + 1) ||
                             at("PSORT", i + 1) || at("CBTREE", i + 1))) {
        addConstraintUsingIndex = true;
        break;
      }
      if (fkNamed && at("KEY", i) && cursor_ + i + 2 < tokens_.size() &&
          !at("(", i + 1) && at("(", i + 2)) {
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
    if (at("AFTER", i) || at("FIRST", i) || at("AUTO_INCREMENT", i) ||
        (at("COMMENT", i) && cursor_ + i + 1 < tokens_.size() &&
         (tokens_[cursor_ + i + 1].kind == TokenKind::String || at("=", i + 1)))) {
      bModeAction = true;
      break;
    }
  }
  bool setWithoutCluster = false;
  bool qualifiedRename = false;
  for (std::size_t i = 0; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
    if (at("SET", i) && ((at("WITHOUT", i + 1) && (at("CLUSTER", i + 2) || at("OIDS", i + 2))) || (at("WITH", i + 1) && at("OIDS", i + 2)))) { setWithoutCluster = true; break; }
    if (at("RENAME", i) && at("TO", i + 1) && cursor_ + i + 3 < tokens_.size() && at(".", i + 3)) {
      qualifiedRename = true;
      break;
    }
  }
  const bool partAction =
      at("(") ||
      at("OF") ||
      (at("NOT") && at("OF", 1)) ||
      addConstraintUsingIndex ||
      clusterOn ||
      setWithoutCluster ||
      qualifiedRename ||
      bModeAction ||
      (at("ADD") && at("(", 1)) ||
      (at("SET") && (at("COMPRESS", 1) || at("NOCOMPRESS", 1))) ||
      at("COMMENT") ||
      at("CHANGE") ||
      (at(",") && at("CHANGE", 1)) ||
      (at("MERGE") && at("PARTITIONS", 1)) ||
      (at("RENAME") && at("PARTITION", 1)) ||
      at("MODIFY") ||
      ((at("SPLIT") || at("ADD") || at("DROP") || at("EXCHANGE") || at("TRUNCATE")) &&
       at("PARTITION", 1));
  if (!partAction) return false;
  CstSpanGuard cst(*this, cst::SyntaxKind::AlterAction, current().range.begin);
  DialectAstParser::parseAlterDialectDdl(*this, s, d);
  return true;
}

ExprId OpenGaussParser::specializedValue() {
  if (at("XMLELEMENT") && at("(", 1)) {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, tok.range.begin);
    expect("(");
    expect("NAME");
    (void)namePart();
    std::vector<ExprId> args;
    while (eat(",")) {
      if (at("XMLATTRIBUTES") && at("(", 1)) {
        take();
        expect("(");
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) --depth;
          take();
        }
      } else {
        args.push_back(expression());
      }
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"XMLELEMENT", false, tok.range}}, std::move(args));
  }
  if (at("COLLATION") && at("FOR", 1) && at("(", 2)) {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, tok.range.begin);
    expect("FOR");
    expect("(");
    const auto arg = expression();
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"COLLATION FOR", false, tok.range}}, {arg});
  }
  if (at("CURSOR") && at("(", 1)) {
    const auto begin = take().range.begin;
    CstSpanGuard cst(*this, cst::SyntaxKind::SubqueryExpression, begin);
    expect("(");
    const auto q = nestedQuery();
    expect(")");
    auto sub = makeExpr(ExprKind::Subquery, {begin, previous().range.end}, {}, {}, {});
    sub.query = q;
    return node(std::move(sub));
  }
  if (at("@@")) {
    const auto begin = take().range.begin;
    CstSpanGuard cst(*this, cst::SyntaxKind::UnaryExpression, begin);
    const auto op = expression(100);
    return node(ExprKind::Unary, {begin, previous().range.end}, "@@", {}, {op});
  }
  if (current().kind == TokenKind::Variable) {
    const auto tok = take();
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::ParameterExpr, tok.range);
    return node(ExprKind::Parameter, tok.range, tok.value, {}, {});
  }
  if (at("@") && cursor_ + 1 < tokens_.size() && !at("@", 1) &&
      (tokens_[cursor_ + 1].kind == TokenKind::Word ||
       tokens_[cursor_ + 1].kind == TokenKind::Identifier)) {
    const auto begin = take().range.begin;
    const auto name = take();
    if (cstRecorder_ && name.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ParameterExpr, {begin, name.range.end});
    return node(ExprKind::Parameter, {begin, name.range.end}, "@" + name.value, {}, {});
  }
  if (at("TIMESTAMPDIFF") && at("(", 1)) {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, tok.range.begin);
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
        args.push_back(node(ExprKind::String, unitTok.range, unit, {}, {}));
      } else {
        args.push_back(expression());
      }
    } else {
      args.push_back(expression());
    }
    while (eat(",")) args.push_back(expression());
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"TIMESTAMPDIFF", false, tok.range}}, std::move(args));
  }
  if (current().kind == TokenKind::Word && !current().value.empty() && current().value.front() == '_' &&
      cursor_ + 2 < tokens_.size() && (at("B", 1) || at("X", 1)) &&
      tokens_[cursor_ + 2].kind == TokenKind::String) {
    const auto begin = take().range.begin;
    take();
    const auto lit = take();
    return node(ExprKind::String, {begin, lit.range.end}, lit.value, {}, {});
  }
  if ((at("SYSDATE") || at("SYSTIMESTAMP")) && !at("(", 1) && !at(".", 1)) {
    const bool sysdate = at("SYSDATE");
    const auto tok = take();
    return node(ExprKind::Call, tok.range, {}, {{sysdate ? "sysdate" : "systimestamp", false, tok.range}}, {});
  }
  return PostgreSQLParser::specializedValue();
}

bool OpenGaussParser::customTableOption(ModelDdl &d) {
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
    CstSpanGuard cst(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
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
    CstSpanGuard cst(*this, cst::SyntaxKind::StorageClause, current().range.begin);
    take();
    if (eat("GROUP")) {
      (void)namePart();
      return true;
    }
    expect("NODE");
    skipBalancedParens();
    return true;
  }
  if (eat("COMPRESS") || eat("NOCOMPRESS")) {
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    return true;
  }
  if (eat("ORIENTATION")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    eat("=");
    if (!eat("ROW")) expect("COLUMN");
    return true;
  }
  if ((at("WITH") || at("WITHOUT")) && at("OIDS", 1)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
    take();
    take();
    return true;
  }
  return PostgreSQLParser::customTableOption(d);
}

bool OpenGaussParser::customTableElement(ModelDdl &) {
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
  const bool hasConstraint = at("CONSTRAINT");
  const bool unnamedConstraint = hasConstraint &&
      (at("UNIQUE", 1) || (at("PRIMARY", 1) && at("KEY", 2)) || (at("FOREIGN", 1) && at("KEY", 2)));
  const std::size_t uOff = hasConstraint ? (unnamedConstraint ? 1 : 2) : 0;
  const bool openGaussUnique =
      at("UNIQUE", uOff) &&
      (unnamedConstraint ||
       at("INDEX", uOff + 1) || at("KEY", uOff + 1) || at("USING", uOff + 1) ||
       (!at("(", uOff + 1) && !at("NULLS", uOff + 1) && cursor_ + uOff + 1 < tokens_.size() &&
        (tokens_[cursor_ + uOff + 1].kind == TokenKind::Word ||
         tokens_[cursor_ + uOff + 1].kind == TokenKind::Identifier)) ||
       (at("(", uOff + 1) && at("(", uOff + 2)));
  if (openGaussUnique) {
    CstSpanGuard cst(*this, cst::SyntaxKind::ConstraintDef, current().range.begin);
    if (eat("CONSTRAINT") && !unnamedConstraint) (void)namePart();
    expect("UNIQUE");
    (void)(eat("INDEX") || eat("KEY"));
    if (!at("USING") && !at("(")) (void)namePart();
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
  const bool openGaussPrimary =
      at("PRIMARY", uOff) && at("KEY", uOff + 1) &&
      (unnamedConstraint || at("USING", uOff + 2) ||
       (!at("(", uOff + 2) && cursor_ + uOff + 2 < tokens_.size() &&
        (tokens_[cursor_ + uOff + 2].kind == TokenKind::Word ||
         tokens_[cursor_ + uOff + 2].kind == TokenKind::Identifier)) ||
       (at("(", uOff + 2) && at("(", uOff + 3)));
  if (openGaussPrimary) {
    CstSpanGuard cst(*this, cst::SyntaxKind::ConstraintDef, current().range.begin);
    if (eat("CONSTRAINT") && !unnamedConstraint) (void)namePart();
    expect("PRIMARY"); expect("KEY");
    if (!at("USING") && !at("(")) (void)namePart();
    if (eat("USING")) (void)namePart();
    skipBalancedParens();
    while (true) {
      if (eat("WITH")) skipBalancedParens();
      else if (at("USING") && at("INDEX", 1) && at("TABLESPACE", 2)) { take(); take(); take(); (void)namePart(); }
      else if (eat("TABLESPACE")) (void)namePart();
      else break;
    }
    return true;
  }
  const bool openGaussForeign =
      at("FOREIGN", uOff) && at("KEY", uOff + 1) &&
      (unnamedConstraint || (!at("(", uOff + 2) && cursor_ + uOff + 2 < tokens_.size() &&
       (tokens_[cursor_ + uOff + 2].kind == TokenKind::Word ||
        tokens_[cursor_ + uOff + 2].kind == TokenKind::Identifier)));
  if (openGaussForeign) {
    CstSpanGuard cst(*this, cst::SyntaxKind::ConstraintDef, current().range.begin);
    if (eat("CONSTRAINT") && !unnamedConstraint) (void)namePart();
    expect("FOREIGN"); expect("KEY");
    if (!at("(")) (void)namePart();
    skipBalancedParens();
    expect("REFERENCES");
    (void)referencedName(NameCompletionKind::Table);
    if (at("(")) skipBalancedParens();
    if (eat("MATCH")) { if (!eat("FULL") && !eat("SIMPLE")) expect("PARTIAL"); }
    while (eat("ON")) {
      if (!eat("DELETE")) expect("UPDATE");
      if (eat("CASCADE") || eat("RESTRICT")) continue;
      if (eat("SET")) { if (!eat("NULL")) expect("DEFAULT"); continue; }
      expect("NO"); expect("ACTION");
    }
    (void)(eat("NOT") && eat("DEFERRABLE"));
    (void)eat("DEFERRABLE");
    if (eat("INITIALLY")) { if (!eat("DEFERRED")) expect("IMMEDIATE"); }
    return true;
  }
  if (at("PARTIAL") && at("CLUSTER", 1) && at("KEY", 2)) {
    CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take(); take(); take();
    skipBalancedParens();
    return true;
  }
  if (!eat("LIKE")) return false;
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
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

bool OpenGaussParser::customAliasBoundary() const {
  return (at("START") && at("WITH", 1)) || (at("CONNECT") && at("BY", 1));
}

void OpenGaussParser::hierarchyClause(ModelStatement &select) {
  if (!customAliasBoundary()) return;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::OracleHierarchyClause, current().range.begin);
  auto &tree = select.hierarchy.emplace();
  const auto condition = [&](std::string_view keyword, ExprId &value, SourceRange &origin) {
    const auto start = previous().range.begin;
    expect(keyword);
    if (keyword == "BY") {
      tree.noCycle = eat("NOCYCLE");
      if (tree.noCycle && at("NOCYCLE")) fail("duplicate NOCYCLE in CONNECT BY");
    }
    value = expression();
    requireScalar(value);
    origin = {start, previous().range.end};
  };
  for (int i = 0; i < 2; ++i) {
    if (!tree.startWith && eat("START")) condition("WITH", tree.startWith, tree.startWithRange);
    else if (!tree.connectBy && eat("CONNECT")) condition("BY", tree.connectBy, tree.connectByRange);
    else break;
  }
  if (customAliasBoundary())
    fail("openGauss hierarchical queries accept at most one START WITH and one CONNECT BY");
  if (at("ORDER") && at("SIBLINGS", 1)) orderBy(select);
}

std::pair<std::string, int> OpenGaussParser::binaryOperator() const {
  if (at("~>~") || at("~>=~") || at("~<~") || at("~<=~") || at("<->") || at(">^") || at("<^") ||
      at("~") || at("&&") || at("@") || at("##") ||
      at("~~") || at("!~~") || at("~~*") || at("!~~*"))
    return {current().value, 70};
  return PostgreSQLParser::binaryOperator();
}

bool OpenGaussParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) {
  if (eat("CHARSET") || (at("CHARACTER") && at("SET", 1))) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, at("CHARACTER") ? current().range.begin : previous().range.begin);
    if (at("CHARACTER")) { take(); take(); }
    eat("=");
    if (current().kind == TokenKind::String) take();
    else (void)namePart();
    return true;
  }
  if (eat("DELTA") || eat("DICTIONARY") || eat("PREFIX") || eat("NUMSTR") || eat("NOCOMPRESS")) {
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    return true;
  }
  return false;
}

bool OpenGaussParser::customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique)
    return false;
  if (!at("(")) return false;
  expect("(");
  do {
    if (at("(")) {
      std::size_t depth = 1;
      take();
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    } else {
      const auto part = namePart();
      constraint.columns.push_back(canon(part));
      constraint.columnOrigins.push_back(part.range);
    }
    (void)(eat("ASC") || eat("DESC"));
    if (eat("NULLS")) {
      if (!eat("FIRST")) expect("LAST");
    }
  } while (eat(","));
  expect(")");
  return true;
}
} // namespace quesail::sql::compiler
