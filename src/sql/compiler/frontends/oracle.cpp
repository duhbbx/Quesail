#include "frontends_oracle.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
namespace quesail::sql::compiler {
ExprId OracleParser::postfix(ExprId base) {
  if (context_.options.extension == SqlExtension::None && !context_.names.oraclePlSql &&
      (at("DAY") || at("YEAR"))) {
    auto cp = makeCheckpoint();
    const bool day = eat("DAY");
    if (!day) take();
    if (eat("(")) { while (!at(")") && current().kind != TokenKind::End) take(); eat(")"); }
    if (eat("TO") && ((day && eat("SECOND")) || (!day && eat("MONTH")))) {
      if (eat("(")) { while (!at(")") && current().kind != TokenKind::End) take(); eat(")"); }
      cp.commit();
      return base;
    }
    cp.restore();
  }
  if (context_.options.extension == SqlExtension::None && !context_.names.oraclePlSql) {
    if (astExpr(base).kind != ExprKind::Call || !at(".")) return base;
    const auto begin = astExpr(base).origin.begin;
    for (std::size_t depth = 0; eat("."); ++depth) {
      if (depth >= context_.options.limits.nesting)
        fail("method chaining exceeds the expression depth limit", DiagnosticCode::ResourceLimit);
      auto method = namePart(true);
      if (eat("(")) {
        std::vector<ExprId> args{base};
        if (!at(")")) do { args.push_back(expression()); } while (eat(","));
        expect(")");
        if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, {begin, previous().range.end});
        base = node(ExprKind::Call, {begin, previous().range.end}, {}, {method}, std::move(args));
      } else {
        if (cstRecorder_ && method.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::OracleRecordFieldExpr, {begin, method.range.end});
        base = node(ExprKind::OracleRecordField, {begin, method.range.end}, {}, {method}, {base});
      }
    }
    return base;
  }
  if ((context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::Dameng) || !context_.names.oraclePlSql)
    return base;
  const auto kind = astExpr(base).kind;
  if (kind != ExprKind::Call) return base;
  const auto begin = astExpr(base).origin.begin;
  for (std::size_t depth = 0; at(".") || at("("); ++depth) {
    if (depth >= context_.options.limits.nesting)
      fail("PL/SQL collection access exceeds the expression depth limit", DiagnosticCode::ResourceLimit);
    if (eat(".")) {
      auto field = namePart(true);
      if (cstRecorder_ && field.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::OracleRecordFieldExpr, {begin, field.range.end});
      base = node(ExprKind::OracleRecordField, {begin, field.range.end}, {}, {field}, {base});
    } else {
      expect("(");
      const auto index = expression();
      requireScalar(index);
      expect(")");
      if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::OracleNestedCollectionExpr, {begin, previous().range.end});
      base = node(ExprKind::OracleNestedCollectionElement, {begin, previous().range.end}, {}, {}, {base, index});
    }
  }
  return base;
}

std::optional<ModelStatement> OracleParser::dialectStatement() {
  if (context_.options.extension != SqlExtension::None &&
      context_.options.extension != SqlExtension::OceanBaseOracle)
    return std::nullopt;
  if (!nameCompletionProbe_ && !context_.names.oraclePlSql &&
      context_.options.extension == SqlExtension::None) {
    if (at("BEGIN")) {
      bool hasEnd = false;
      for (std::size_t i = 1; cursor_ + i < tokens_.size(); ++i) {
        if (at("END", i)) { hasEnd = true; break; }
      }
      if (hasEnd) return DialectAstParser::parseRoutineBlock(*this, false);
    } else if (at("DECLARE")) {
      bool sawBegin = false, hasEnd = false, hasForall = false;
      for (std::size_t i = 1; cursor_ + i < tokens_.size(); ++i) {
        if (at("FORALL", i)) { hasForall = true; break; }
        if (!sawBegin && at("BEGIN", i)) sawBegin = true;
        else if (sawBegin && at("END", i)) { hasEnd = true; break; }
      }
      if (hasEnd && !hasForall) return DialectAstParser::parseRoutineBlock(*this, false);
    }
  }
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    int pDepth = 0;
    bool seenFrom = false;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pDepth;
      else if (at(")", i) && pDepth > 0) --pDepth;
      if (pDepth == 0) {
        if (at("FROM", i)) seenFrom = true;
        else if (!seenFrom && at("SELECT") && at("INTO", i) &&
                 !context_.names.oracleBulkSelect &&
                 !(i >= 2 && at("BULK", i - 2) && at("COLLECT", i - 1)))
          return DialectAstParser::parseSession(*this);
      }
      if ((at("JSON_SERIALIZE", i) && at("(", i + 1)) ||
          (at("PIVOT", i) && at("XML", i + 1) && at("(", i + 2)) ||
          (at("MODEL", i) && (at("DIMENSION", i + 1) || at("PARTITION", i + 1) ||
                              at("RETURN", i + 1) || at("MAIN", i + 1) || at("REFERENCE", i + 1))))
        return DialectAstParser::parseSession(*this);
      if ((at("XMLQUERY", i) || at("XMLEXISTS", i) || at("XMLCOLATTVAL", i) ||
           at("XMLROOT", i) || at("XMLPI", i) || at("XMLELEMENT", i) ||
           at("XMLFOREST", i) || at("XMLSERIALIZE", i)) && at("(", i + 1))
        return DialectAstParser::parseSession(*this);
      if (at("(", i) && at("+", i + 1) && at(")", i + 2))
        return DialectAstParser::parseSession(*this);
      if (i > 1 && (at("ANY", i) || at("ALL", i) || at("SOME", i)) &&
          at("(", i + 1) && !at("SELECT", i + 2) && !at("WITH", i + 2) &&
          (at("=", i - 1) || at("!=", i - 1) || at("<>", i - 1) ||
           at("<", i - 1) || at(">", i - 1) || at("<=", i - 1) || at(">=", i - 1)))
        return DialectAstParser::parseSession(*this);
      if ((at("COUNT", i) || at("SUM", i) || at("AVG", i) || at("MIN", i) || at("MAX", i)) &&
          at("(", i + 1) && at("UNIQUE", i + 2))
        return DialectAstParser::parseSession(*this);
      if ((at("MULTISET", i) && at("(", i + 1)) ||
          (at("USING", i) && at("*", i + 1) && at(")", i + 2)))
        return DialectAstParser::parseSession(*this);
      if (seenFrom && pDepth == 0 && at("PARTITION", i) && at("BY", i + 1) && at("(", i + 2))
        return DialectAstParser::parseSession(*this);
      if (seenFrom && pDepth == 0 && at("IN", i) && !at("(", i + 1) &&
          cursor_ + i + 1 < tokens_.size() &&
          !(i >= 1 && (at("STORE", i - 1) || at("LOG", i - 1) || at("IS", i - 1) ||
                       at("TIME", i - 1) || at("TYPE", i - 1)))) {
        const auto &nxt = tokens_[cursor_ + i + 1];
        if (nxt.kind == TokenKind::String || nxt.kind == TokenKind::Number ||
            ((nxt.kind == TokenKind::Word || nxt.kind == TokenKind::Identifier) &&
             (at("(", i + 2) || at(".", i + 2))))
          return DialectAstParser::parseSession(*this);
      }
      if (at("IS", i)) {
        const std::size_t val = at("NOT", i + 1) ? i + 2 : i + 1;
        if (at("NAN", val) || at("INFINITE", val) || at("TRUE", val) || at("FALSE", val) ||
            (at("JSON", val) && at("(", val + 1) && (at("LAX", val + 2) || at("STRICT", val + 2))))
          return DialectAstParser::parseSession(*this);
      }
    }
  }
  if (context_.options.extension != SqlExtension::None)
    return std::nullopt;
  if (at("ANALYZE") || (at("FLASHBACK") && (at("TABLE", 1) || at("DATABASE", 1))))
    return DialectAstParser::parseMaintenance(*this);
  if (at("EXPLAIN") && at("PLAN", 1))
    return DialectAstParser::parseDialectExplain(*this);
  if (at("ALTER") && at("SYSTEM", 1))
    return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("SESSION", 1) &&
      (at("ADVISE", 2) || at("ENABLE", 2) || at("DISABLE", 2) || at("FORCE", 2)))
    return DialectAstParser::parseSession(*this);
  if (at("DROP") && at("PACKAGE", 1) &&
      ((at("IF", 2) && at("EXISTS", 3)) ||
       (at("BODY", 2) && at("IF", 3) && at("EXISTS", 4))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("PURGE") && (at("TABLE", 1) || at("INDEX", 1) || at("RECYCLEBIN", 1) ||
                      at("DBA_RECYCLEBIN", 1) || at("TABLESPACE", 1)))
    return DialectAstParser::parseMaintenance(*this);
  if (at("DROP") && at("DATABASE", 1) &&
      (cursor_ + 2 >= tokens_.size() || at(";", 2) || at("INCLUDING", 2)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("DROP") && at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("DROP") && (at("TABLE", 1) || at("VIEW", 1)) && !at("IF", 2)) {
    for (std::size_t i = 3; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("IF", i) && at("EXISTS", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if ((at("CREATE") || at("ALTER") || at("DROP")) && at("DISKGROUP", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("GRANT") || at("REVOKE")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("ON", i) && at("TABLE", i + 1)) ||
          (at("USAGE", i) && at("ON", i + 1) && at("SEQUENCE", i + 2)))
        return DialectAstParser::parseGrantRevoke(*this);
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER");
  if (!create && !alter && !at("DROP")) return std::nullopt;
  std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
  if (create && (at("EDITIONABLE", off) || at("NONEDITIONABLE", off))) ++off;
  auto wordAt = [&](std::size_t i) -> std::string {
    return (cursor_ + i < tokens_.size()) ? asciiUpper(tokens_[cursor_ + i].value) : std::string{};
  };
  const auto w1 = wordAt(off), w2 = wordAt(off + 1);
  if ((create || alter) && w1 == "SEQUENCE") {
    for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("SHARING", i) && at("=", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (create && w1 == "MATERIALIZED" && w2 == "VIEW") {
    for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i) {
      if (at("ENCRYPT", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (create && w1 == "TABLE") {
    std::size_t tOff = off + 1;
    while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
    ++tOff;
    if (cursor_ + tOff < tokens_.size() && at("OF", tOff))
      return DialectAstParser::parseAdminDdl(*this);
    int pDepth = 0;
    bool sawCols = false;
    for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) { ++pDepth; sawCols = true; }
      else if (at(")", i) && pDepth > 0) --pDepth;
      else if (sawCols && pDepth == 0 && at("STORAGE", i) && at("(", i + 1) && !at("ON", i + 2))
        return DialectAstParser::parseAdminDdl(*this);
      if ((at("ANNOTATIONS", i) && at("(", i + 1)) ||
          (at("IDENTITY", i) && (at("(", i + 1) || at("START", i + 1) || at("MAXVALUE", i + 1) || at("MINVALUE", i + 1) ||
                                 at("INCREMENT", i + 1) || at("CACHE", i + 1) || at("NOCACHE", i + 1) ||
                                 at("CYCLE", i + 1) || at("NOCYCLE", i + 1))) ||
          (at("NOT", i) && at("NULL", i + 1) && (at("ENABLE", i + 2) || at("DISABLE", i + 2))) ||
          (at("LOB", i) && at("(", i + 1)) ||
          (at("USING", i) && at("INDEX", i + 1) && (at("ENABLE", i + 2) || at("DISABLE", i + 2))) ||
          (at("ORGANIZATION", i) && at("EXTERNAL", i + 1)) ||
          (at("PARTITION", i) && at("BY", i + 1) &&
           (at("PARTITIONSET", i + 2) || (at("CONSISTENT", i + 2) && at("HASH", i + 3)))) ||
          (at("INDEXING", i) && (at("ON", i + 1) || at("OFF", i + 1))))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (create && (w1 == "INDEX" || (w1 == "UNIQUE" && w2 == "INDEX"))) {
    const std::size_t idxOff = w1 == "UNIQUE" ? off + 2 : off + 1;
    for (std::size_t i = idxOff; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if (at("ON", i)) {
        std::size_t j = i + 1;
        while (cursor_ + j + 1 < tokens_.size() && at(".", j + 1)) j += 2;
        ++j;
        if (cursor_ + j + 1 < tokens_.size() &&
            (tokens_[cursor_ + j].kind == TokenKind::Word || tokens_[cursor_ + j].kind == TokenKind::Identifier) &&
            at("(", j + 1))
          return DialectAstParser::parseAdminDdl(*this);
        break;
      }
    }
  }
  if (create) {
    std::size_t vOff = off;
    if (at("FORCE", vOff) || at("NOFORCE", vOff)) ++vOff;
    if (at("VIEW", vOff)) {
      ++vOff;
      while (cursor_ + vOff + 1 < tokens_.size() && at(".", vOff + 1)) vOff += 2;
      ++vOff;
      if (cursor_ + vOff < tokens_.size() && at("OF", vOff))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (w1 == "TRIGGER" && (create || !alter))
    return DialectAstParser::parseRoutineBlock(*this, false);
  if (create && w1 == "TYPE" && w2 == "BODY")
    return DialectAstParser::parseRoutineBlock(*this, true);
  const bool singleObj =
      w1 == "TYPE" || w1 == "DIRECTORY" || w1 == "PROFILE" || w1 == "CONTEXT" ||
      w1 == "CLUSTER" || w1 == "DIMENSION" || w1 == "INDEXTYPE" || w1 == "OPERATOR" ||
      w1 == "OUTLINE" || w1 == "ROLE" || w1 == "USER" || w1 == "HIERARCHY" || w1 == "LIBRARY" ||
      (create && (w1 == "SPFILE" || w1 == "PFILE" || w1 == "CONTROLFILE"));
  if (alter && w1 == "TABLE") {
    std::size_t tOff = off + 1;
    while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
    ++tOff;
    if (cursor_ + tOff + 1 < tokens_.size() && at("MODIFY", tOff) &&
        (at("SUBPARTITION", tOff + 1) ||
         (at("NESTED", tOff + 1) && at("TABLE", tOff + 2))))
      return DialectAstParser::parseAdminDdl(*this);
    for (std::size_t i = tOff; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("EXCEPTIONS", i) && at("INTO", i + 1))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  const bool doubleObj =
      (create && (w1 == "BLOCKCHAIN" || w1 == "IMMUTABLE" || w1 == "PRIVATE") &&
       (w2 == "TABLE" || w2 == "TEMPORARY")) ||
      (create && w1 == "TABLESPACE" && w2 == "SET") ||
      (create && ((w1 == "ROLLBACK" && w2 == "SEGMENT") || (w1 == "PUBLIC" && w2 == "ROLLBACK"))) ||
      (w1 == "AUDIT" && w2 == "POLICY") ||
      (w1 == "FLASHBACK" && w2 == "ARCHIVE") ||
      (w1 == "RESTORE" && w2 == "POINT") ||
      (w1 == "PMEM" && w2 == "FILESTORE") ||
      (w1 == "MATERIALIZED" && w2 == "ZONEMAP") ||
      (w1 == "ANALYTIC" && w2 == "VIEW") ||
      (w1 == "ATTRIBUTE" && w2 == "DIMENSION") ||
      (w1 == "LOCKDOWN" && w2 == "PROFILE") ||
      (w1 == "PLUGGABLE" && w2 == "DATABASE");
  if (!singleObj && !doubleObj) return std::nullopt;
  return DialectAstParser::parseAdminDdl(*this);
}

ExprId OracleParser::specializedValue() {
  if ((context_.options.extension == SqlExtension::None ||
       context_.options.extension == SqlExtension::Dameng) &&
      at("(", 1) && current().kind == TokenKind::Word) {
    const auto name = asciiUpper(current().value);
    if (name == "CURSOR") {
      const auto tok = take();
      CstSpanGuard cst(*this, cst::SyntaxKind::SubqueryExpression, tok.range.begin);
      expect("(");
      auto sub = makeExpr(ExprKind::Subquery, {tok.range.begin, tok.range.begin}, {}, {}, {});
      sub.query = nestedQuery();
      expect(")");
      sub.origin.end = previous().range.end;
      return node(std::move(sub));
    }
    if (name == "CHR" || name == "TRANSLATE") {
      bool hasUsing = false;
      int depth = 1;
      for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size(); ++i) {
        if (at("(", i)) ++depth;
        else if (at(")", i)) --depth;
        else if (depth == 1 && at("USING", i)) { hasUsing = true; break; }
      }
      if (hasUsing) {
        const auto tok = take();
        expect("(");
        const auto arg = expression();
        expect("USING");
        (void)namePart();
        expect(")");
        return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{name, false, tok.range}}, {arg});
      }
    }
  }
  if (context_.options.extension != SqlExtension::None || !at("(", 1) || current().kind != TokenKind::Word)
    return Parser::specializedValue();
  const auto name = asciiUpper(current().value);
  const bool xmlFn =
      name == "XMLROOT" || name == "XMLPI" || name == "XMLAGG" || name == "XMLPARSE" ||
      name == "XMLSERIALIZE" || name == "XMLELEMENT" || name == "XMLFOREST" ||
      name == "XMLATTRIBUTES" || name == "VALIDATE_CONVERSION" || name == "SET";
  const bool convFn =
      name == "TO_NUMBER" || name == "TO_DATE" || name == "TO_TIMESTAMP" ||
      name == "TO_TIMESTAMP_TZ" || name == "TO_DSINTERVAL" || name == "TO_YMINTERVAL" ||
      name == "TO_BINARY_FLOAT" || name == "TO_BINARY_DOUBLE";
  bool hasDefault = false;
  if (convFn) {
    int depth = 1;
    for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size(); ++i) {
      if (at("(", i)) ++depth;
      else if (at(")", i)) --depth;
      else if (depth == 1 && at("DEFAULT", i)) { hasDefault = true; break; }
    }
  }
  if (name == "JSON_OBJECTAGG" || name == "JSON_ARRAYAGG" || name == "JSON_OBJECT" || name == "JSON_ARRAY") {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, tok.range.begin);
    expect("(");
    std::vector<ExprId> args;
    if (name == "JSON_OBJECTAGG") {
      eat("KEY");
      args.push_back(expression());
      (void)(eat("VALUE") || eat("IS"));
      args.push_back(expression());
    } else if (name == "JSON_ARRAYAGG") {
      args.push_back(expression());
    }
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{name, false, tok.range}}, std::move(args));
  }
  if (name == "JSON_VALUE" || name == "JSON_QUERY" || name == "JSON_EXISTS") {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::FunctionCall, tok.range.begin);
    expect("(");
    std::vector<ExprId> args;
    args.push_back(expression());
    if (eat("FORMAT")) eat("JSON");
    expect(",");
    args.push_back(expression());
    while (!at(")") && current().kind != TokenKind::End) {
      if (eat("PASSING")) {
        do {
          (void)expression();
          eat("AS");
          if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) take();
        } while (eat(","));
      } else if (eat("RETURNING")) {
        (void)typeSpec();
      } else if (eat("FORMAT")) {
        eat("JSON");
      } else if (eat("PRETTY") || eat("ASCII") || eat("TRUNCATE") || eat("WRAPPER")) {
      } else if (eat("ALLOW") || eat("DISALLOW")) {
        eat("SCALARS");
      } else if (eat("WITH") || eat("WITHOUT")) {
        (void)(eat("CONDITIONAL") || eat("UNCONDITIONAL"));
        eat("ARRAY");
        eat("WRAPPER");
      } else if (eat("DEFAULT")) {
        args.push_back(expression());
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else if (eat("NULL") || eat("ERROR") || eat("TRUE") || eat("FALSE")) {
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else if (eat("EMPTY")) {
        (void)(eat("ARRAY") || eat("OBJECT"));
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else {
        break;
      }
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{name, false, tok.range}}, std::move(args));
  }
  if (!xmlFn && !hasDefault) return Parser::specializedValue();
  const auto tok = take();
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) --depth;
    take();
  }
  return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
               {{name, false, tok.range}}, {});
}
ExprId Parser::oracleListAgg(QualifiedName name, std::size_t begin) {
  CstSpanGuard listAggCst(*this, cst::SyntaxKind::OracleListAggClause, begin);
  auto syntax = std::make_shared<OracleListAgg>();
  const bool distinct = eat("DISTINCT");
  if (!distinct) eat("ALL");
  const auto value = [&]() {
    const auto id = expression();
    requireScalar(id);
    if (astExpr(id).kind == ExprKind::Star)
      fail("LISTAGG requires an expression instead of a wildcard");
    return id;
  };
  std::vector<ExprId> operands{value()};
  if (eat(",")) operands.push_back(value());
  syntax->arguments = operands.size();
  if (eat("ON")) {
    syntax->overflowRange.begin = previous().range.begin;
    expect("OVERFLOW");
    if (eat("ERROR")) syntax->overflow = ListAggOverflow::Error;
    else {
      expect("TRUNCATE");
      syntax->overflow = ListAggOverflow::Truncate;
      if (!at(")") && !at("WITH") && !at("WITHOUT")) {
        operands.push_back(value());
        syntax->indicator = true;
      }
      if (eat("WITH")) syntax->count = ListAggOverflowCount::WithCount;
      else if (eat("WITHOUT")) syntax->count = ListAggOverflowCount::WithoutCount;
      if (syntax->count != ListAggOverflowCount::Default) expect("COUNT");
    }
    syntax->overflowRange.end = previous().range.end;
  }
  expect(")");
  if (eat("WITHIN")) {
    CstSpanGuard wgCst(*this, cst::SyntaxKind::WithinGroupClause, previous().range.begin);
    expect("GROUP");
    expect("(");
    expect("ORDER");
    expect("BY");
    do {
      if (syntax->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail("LISTAGG ordering key limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      operands.push_back(value());
      WindowOrdering order;
      order.descending = eat("DESC");
      if (!order.descending) order.explicitAscending = eat("ASC");
      if (eat("NULLS")) {
        if (eat("FIRST")) order.nulls = "FIRST";
        else { expect("LAST"); order.nulls = "LAST"; }
      }
      syntax->ordering.push_back(std::move(order));
    } while (eat(","));
    expect(")");
  }
  auto out = makeExpr(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  out.distinct = distinct;
  out.oracleMut().listAgg = std::move(syntax);
  return node(std::move(out));
}
// Native Oracle uses the same error logging production on four writes.
// For MERGE it precedes RETURNING, for the other three it follows it.
void Parser::oracleErrorLogging(ModelStatement &statement) {
  if (context_.dialect != Dialect::Oracle || context_.options.extension != SqlExtension::None) return;
  const auto offer = [&](const char *word) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    nameCompletionProbe_->keywords.emplace_back(word);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  offer("LOG ERRORS");
  if (!eat("LOG")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::OracleErrorLoggingClause, previous().range.begin);
  auto &log = statement.mutExt().oracleErrorLogging.emplace();
  log.origin.begin = previous().range.begin;
  offer("ERRORS");
  expect("ERRORS");
  offer("INTO");
  if (eat("INTO")) {
    const auto table = referencedName(NameCompletionKind::Table);
    if (table.size() > 2)
      fail("LOG ERRORS INTO accepts only a local [schema.]table");
    log.table = canon(table);
    log.tableOrigin = {table.front().range.begin, table.back().range.end};
  }
  if (eat("(")) {
    log.tag = expression();
    requireScalar(log.tag);
    expect(")");
  }
  offer("REJECT LIMIT");
  if (eat("REJECT")) {
    offer("LIMIT");
    expect("LIMIT");
    offer("UNLIMITED");
    log.unlimited = eat("UNLIMITED");
    if (!log.unlimited) log.rejectLimit = ddlUnsignedInteger();
  }
  log.origin.end = previous().range.end;
}

ModelStatement Parser::defaultPackageStatement() {
  fail("package syntax requires the Oracle frontend",DiagnosticCode::UnsupportedSyntax);
}
ModelStatement OracleParser::packageStatement() { return compatiblePackageStatement(); }

ModelStatement Parser::compatiblePackageStatement() {
  CstSpanGuard pkgCst(*this, cst::SyntaxKind::PackageSpec, current().range.begin);
  const bool edb = context_.options.extension == SqlExtension::EdbAdvancedServer;
  const auto packageType = [&] {
    auto type = typeSpec();
    if (!edb || !eat("%")) return type;
    if (eat("TYPE")) type.anchor = TypeAnchor::Type;
    else {
      expect("ROWTYPE");
      type.anchor = TypeAnchor::RowType;
    }
    type.origin.end = previous().range.end;
    return type;
  };
  ModelStatement result;
  result.kind=StatementKind::Package;
  auto package=std::make_shared<ModelPackage>();
  package->drop=eat("DROP");
  if(!package->drop) {
    expect("CREATE");
    if(eat("OR")) {expect("REPLACE");package->replace=true;}
    if(!edb && eat("EDITIONABLE"))package->edition=PackageEdition::Editionable;
    else if(!edb && eat("NONEDITIONABLE"))package->edition=PackageEdition::NonEditionable;
    if (context_.options.extension == SqlExtension::MariaDbOracle && eat("DEFINER")) {
      expect("=");
      if (eat("CURRENT_USER")) {
        if (eat("(")) expect(")");
      } else if (!eat("CURRENT_ROLE")) {
        const auto takeAccount = [&] {
          if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier &&
              current().kind != TokenKind::String)
            fail("expected a MariaDB package definer account component");
          take();
        };
        takeAccount();
        if (eat("@")) takeAccount();
      }
    }
  }
  expect("PACKAGE");
  if (at("BODY") && !package->drop)
    fail("CREATE PACKAGE BODY uses the procedural compiler", DiagnosticCode::UnsupportedSyntax);
  package->bodyOnly = package->drop && eat("BODY");
  if (context_.options.extension == SqlExtension::MariaDbOracle) {
    if (package->drop) {
      if (eat("IF")) expect("EXISTS");
    } else if (eat("IF")) {
      expect("NOT");
      expect("EXISTS");
    }
  }
  package->name = canon(package->drop ? referencedName(NameCompletionKind::Package) : qualifiedName());
  if(package->name.size()>2)fail("package names allow only a schema qualifier");
  if(!package->drop) {
    if(eat("AUTHID")) {
      if(eat("CURRENT_USER"))package->auth=PackageAuth::CurrentUser;
      else {expect("DEFINER");package->auth=PackageAuth::Definer;}
    }
    if(!eat("AS"))expect("IS");
    while(!at("END")) {
      syntaxNode();
      using Kind=PackageDeclarationKind;
      BasicPackageDeclaration<std::string,std::vector<std::string>> declaration;
      declaration.origin.begin=current().range.begin;
      if (edb && eat("PRAGMA")) {
        expect("RESTRICT_REFERENCES");
        expect("(");
        BasicPackageRestriction<std::string> pragma;
        pragma.origin.begin = declaration.origin.begin;
        if (eat("DEFAULT")) pragma.routine = "DEFAULT";
        else pragma.routine = canon(namePart());
        expect(",");
        do {
          if (completionNameAhead()) nameCompletionProbe_->keywords = {"RNDS", "RNPS", "TRUST", "WNDS", "WNPS"};
          const auto flag = asciiUpper(current().value);
          if (current().kind != TokenKind::Word ||
              (flag != "RNDS" && flag != "RNPS" && flag != "TRUST" && flag != "WNDS" && flag != "WNPS"))
            fail("invalid EDB RESTRICT_REFERENCES flag");
          syntaxNode();
          take();
          pragma.flags.push_back(flag);
        } while (eat(","));
        expect(")");
        expect(";");
        pragma.origin.end = previous().range.end;
        package->edbRestrictions.push_back(std::move(pragma));
        continue;
      }
      if (edb && at("CURSOR"))
        fail("EDB public static cursor declarations require procedural catalog binding", DiagnosticCode::UnsupportedSyntax);
      if (edb && eat("TYPE")) {
        declaration.name = canon(namePart());
        expect("IS");
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"RECORD", "REF CURSOR"};
        if (eat("RECORD")) {
          declaration.kind = Kind::RecordType;
          expect("(");
          do {
            syntaxNode();
            auto &field = declaration.recordFields.emplace_back();
            field.origin.begin = current().range.begin;
            field.name = canon(namePart());
            field.type = packageType();
            if (eat("NOT")) {
              expect("NULL");
              field.notNull = true;
            }
            if (eat("DEFAULT") || eat(":=")) {
              field.initializer = expression();
              requireScalar(field.initializer);
            }
            field.origin.end = previous().range.end;
          } while (eat(","));
          expect(")");
        } else {
          expect("REF");
          expect("CURSOR");
          declaration.kind = Kind::RefCursorType;
          if (eat("RETURN")) declaration.cursorResult = packageType();
        }
        expect(";");
        declaration.origin.end = previous().range.end;
        package->declarations.push_back(std::move(declaration));
        continue;
      }
      const bool procedure=eat("PROCEDURE");
      const bool function=!procedure && eat("FUNCTION");
      declaration.name=canon(namePart());
      if(procedure || function) {
        declaration.kind=procedure?Kind::Procedure:Kind::Function;
        if(eat("(")) {
          do {
            syntaxNode();
            if (context_.options.extension == SqlExtension::Dameng &&
                declaration.parameters.size() >= damengModuleParameterLimit)
              fail("a Dameng module accepts at most 2100 parameters", DiagnosticCode::InvalidQueryShape);
            BasicPackageParameter<std::string,std::vector<std::string>> parameter;
            parameter.origin.begin=current().range.begin;
            parameter.name=canon(namePart());
            if(eat("IN"))parameter.mode=eat("OUT")?ParameterMode::InOut:ParameterMode::In;
            else if (eat("OUT"))
              parameter.mode = context_.options.extension == SqlExtension::Dameng && eat("IN")
                  ? ParameterMode::InOut : ParameterMode::Out;
            parameter.noCopy=!edb && eat("NOCOPY");
            parameter.type=packageType();
            if(eat("DEFAULT") || eat(":=")) {
              parameter.defaultValue=expression();
              requireScalar(parameter.defaultValue);
            }
            parameter.origin.end=previous().range.end;
            declaration.parameters.push_back(std::move(parameter));
          } while(eat(","));
          expect(")");
        }
        if(function) {
          expect("RETURN");
          declaration.type=packageType();
          declaration.deterministic=eat("DETERMINISTIC");
          if (completionNameAhead() && !declaration.deterministic && package->auth != PackageAuth::CurrentUser &&
              featureStatus(context_.dialect, context_.options, SqlFeature::OracleTableMacro) == FeatureStatus::Available)
            nameCompletionProbe_->keywords.emplace_back("SQL_MACRO");
        }
        if (at("SQL_MACRO")) {
          if (!function || declaration.deterministic || package->auth == PackageAuth::CurrentUser)
            fail("SQL_MACRO requires a function in a definer-rights package without DETERMINISTIC",
                 DiagnosticCode::InvalidQueryShape);
          const auto available = [&](SqlFeature feature, const char *requirement) {
            const auto status = featureStatus(context_.dialect, context_.options, feature);
            if (status == FeatureStatus::RequiresNewerVersion) fail(requirement, DiagnosticCode::UnsupportedVersion);
            if (status == FeatureStatus::Unavailable)
              fail("SQL_MACRO is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
          };
          available(SqlFeature::OracleTableMacro, "SQL_MACRO requires Oracle 19.7 or later");
          auto &macro = declaration.oracleSqlMacro.emplace();
          macro.origin = take().range;
          if (at("(")) {
            available(SqlFeature::OracleExplicitMacroKind, "explicit SQL_MACRO kind requires Oracle 21c or later");
            take();
            if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE", "SCALAR", "TYPE =>"};
            if (eat("TYPE")) {
              expect("=>");
              if (completionNameAhead()) nameCompletionProbe_->keywords = {"TABLE", "SCALAR"};
            }
            if (eat("SCALAR")) macro.kind = OracleSqlMacroKind::Scalar;
            else expect("TABLE");
            expect(")");
            macro.explicitKind = true;
            macro.origin.end = previous().range.end;
          }
        }
      } else if(eat("EXCEPTION"))declaration.kind=Kind::Exception;
      else {
        const bool constant=eat("CONSTANT");
        declaration.kind=constant?Kind::Constant:Kind::Variable;
        declaration.type=packageType();
        if(eat("DEFAULT") || eat(":=")) {
          declaration.initializer=expression();
          requireScalar(declaration.initializer);
        }
      }
      expect(";");
      declaration.origin.end=previous().range.end;
      package->declarations.push_back(std::move(declaration));
    }
    expect("END");
    if(nameToken())package->endName=canon(namePart());
  }
  result.package=std::move(package);
  return result;
}
Parser::DdlGrammar OracleParser::ddlGrammar() const {
  DdlGrammar g;
  g.oracle = true;
  return g;
}
Parser::DmlGrammar OracleParser::dmlGrammar() const {
  DmlGrammar g;
  g.qualifiedAssignment = true;
  g.updateFrom = true;
  g.returning = true;
  g.returningInto = true;
  g.defaultValues = false;
  g.multiValues = false;
  g.leadingWith = false;
  return g;
}
bool OracleParser::nameToken() const {
  if (context_.names.oraclePlSql && (context_.options.extension == SqlExtension::None || context_.options.extension == SqlExtension::Dameng) &&
      (at("STORED") || at("ROWS"))) return true;
  if (context_.options.extension == SqlExtension::Dameng && at("TIME") && !at("ZONE", 1) &&
      !(cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)) return true;
  return at("VALUE") || at("KEY") || at("SEQUENCE") ||
         (context_.options.extension == SqlExtension::None &&
          (at("TOP") || at("MODEL") || at("NULLS") || at("LINK") || (at("OVER") && !at("(", 1)))) ||
         (!at("LEVEL") && !at("PRIOR") && Parser::nameToken());
}
bool OracleParser::dialectRowSourceAhead() const {
  if ((at("TABLE") || at("XMLTABLE")) && at("(", 1)) return true;
  if (!nameToken()) return false;
  std::size_t last = 0;
  while (last < 4 && at(".", last + 1)) last += 2;
  return at("(", last + 1);
}
ModelTable OracleParser::dialectRowSource() {
  const auto begin = current().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::TableSourceNode, begin);
  ModelTable source;
  auto rowPtr = std::make_shared<ModelOracleRowSource>();
  auto &row = rowPtr->syntax;
  if (at("XMLTABLE")) {
    row.form = OracleRowSource::Form::Function;
    const auto tok = take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    row.value = node(ExprKind::Call, {begin, previous().range.end}, {},
                      {{"XMLTABLE", false, tok.range}}, {});
  } else if (eat("TABLE")) {
    row.form = OracleRowSource::Form::Collection;
    expect("(");
    if (queryAhead()) {
      const auto queryStart = current().range.begin;
      const auto query = nestedQuery();
      auto subquery = makeExpr(ExprKind::Subquery, {queryStart, previous().range.end}, {}, {}, {});
      subquery.query = query;
      row.value = node(std::move(subquery));
    } else {
      row.value = expression();
      requireScalar(row.value);
    }
    expect(")");
  } else {
    noteReferencedName(NameCompletionKind::RowFunction);
    row.value = primary();
    const auto &call = astExpr(row.value);
    if (call.kind != ExprKind::Call || call.name.empty() || call.distinct || call.extraOrEmpty().withinGroup ||
        call.extraOrEmpty().window || call.oracleOrEmpty().listAgg ||
        std::any_of(call.operands.begin(), call.operands.end(), [&](const auto id) {
          return astExpr(id).kind == ExprKind::Star;
        }))
      fail("expected a table function call in Oracle FROM");
  }
  row.origin = {begin, previous().range.end};
  source.oracleRowSource = std::move(rowPtr);
  if (const auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  source.sourceRange = {begin, previous().range.end};
  return source;
}
void OracleParser::hierarchyClause(ModelStatement &s) {
  if (!at("START") && !at("CONNECT")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::OracleHierarchyClause, current().range.begin);
  auto &hierarchy = s.hierarchy.emplace();
  while (at("START") || at("CONNECT")) {
    const bool start = at("START");
    auto &condition = start ? hierarchy.startWith : hierarchy.connectBy;
    auto &range = start ? hierarchy.startWithRange : hierarchy.connectByRange;
    if (condition && start) fail("duplicate START WITH clause");
    if (condition) {
      const bool dm = context_.options.extension == SqlExtension::Dameng;
      fail(std::string("multiple CONNECT BY clauses are outside the documented ") +
               (dm ? "Dameng" : "Oracle") + " hierarchy grammar",
           DiagnosticCode::UnsupportedSyntax);
    }
    const auto clause = take();
    expect(start ? "WITH" : "BY");
    if (!start) hierarchy.noCycle = eat("NOCYCLE");
    condition = expression();
    requireScalar(condition);
    range = {clause.range.begin, previous().range.end};
  }
  if (at("WHERE"))
    fail(std::string(context_.options.extension == SqlExtension::Dameng ? "Dameng" : "Oracle") +
         " WHERE must precede START WITH and CONNECT BY");
}
ExprId OracleParser::paginationExpression() {
  if (at("ROW") || at("ROWS") || at("ONLY") || at("WITH") || at("PERCENT") || at("OFFSET") || at("FETCH"))
    fail(std::string("expected ") +
         (context_.options.extension == SqlExtension::Dameng ? "a Dameng" : "an Oracle") +
         " row-count/offset expression");
  struct CompletionScope {
    bool &active;
    bool previous;
    ~CompletionScope() { active = previous; }
  } scope{oraclePaginationExpression_, oraclePaginationExpression_};
  oraclePaginationExpression_ = nameCompletionProbe_ != nullptr;
  const auto root = expression(51);
  requireScalar(root);
  return root;
}
void OracleParser::pagination(ModelStatement &s) {
  if ((at("OFFSET") || at("FETCH")) && !context_.options.oracleAtLeast(12))
    fail("Oracle OFFSET and FETCH require Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
  const auto complete = [&](std::initializer_list<const char *> alternatives, bool value = false) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.oraclePagination = true;
    site.oraclePaginationValue = value;
    site.keywordPunctuation = true;
    site.keywords.assign(alternatives.begin(), alternatives.end());
  };
  if (eat("OFFSET")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
    complete({"NULL"}, true);
    s.offset = paginationExpression();
    complete({"ROWS", "ROW"});
    if (!eat("ROW")) expect("ROWS");
    s.limitSyntax = LimitSyntax::Fetch;
    complete({"FETCH FIRST", "FETCH NEXT"});
  }
  if (eat("FETCH")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
    complete({"FIRST", "NEXT"});
    if (!eat("FIRST")) expect("NEXT");
    complete({"ROWS", "ROW", "NULL"}, true);
    if (at("ROW") || at("ROWS")) {
      s.limit = node(ExprKind::Number, current().range, "1", {}, {});
    } else {
      s.limit = paginationExpression();
      complete({"ROWS", "ROW", "PERCENT"});
      if (eat("PERCENT")) {
        s.limitUnit = RowLimitUnit::Percent;
        complete({"ROWS", "ROW"});
      }
    }
    if (!eat("ROW")) expect("ROWS");
    complete({"ONLY", "WITH TIES"});
    if (eat("WITH")) {
      complete({"TIES"});
      expect("TIES");
      s.limitWithTies = true;
    } else {
      expect("ONLY");
    }
    s.limitSyntax = LimitSyntax::Fetch;
  }
  if (at("OFFSET") || at("FETCH"))
    fail(std::string(context_.options.extension == SqlExtension::Dameng ? "Dameng" : "Oracle") +
         " row limiting requires OFFSET before a single FETCH clause");
}
void OracleParser::lockingRead(ModelStatement &s) {
  if (!at("FOR")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::RowLockClause, current().range.begin);
  syntaxNode();
  ModelRowLock lock;
  lock.origin.begin = take().range.begin;
  expect("UPDATE");
  if (eat("OF")) {
    do {
      syntaxNode();
      lock.targets.push_back(canon(qualifiedName()));
    } while (eat(","));
  }
  if (eat("NOWAIT")) lock.wait = RowLockWait::NoWait;
  else if (eat("SKIP")) {
    expect("LOCKED");
    lock.wait = RowLockWait::SkipLocked;
  } else if (eat("WAIT")) {
    const auto requireExtendedWait = [&] {
      const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExtendedRowLockWait);
      if (status != FeatureStatus::Available)
        fail("WAIT FOREVER and explicit WAIT units require Oracle 26ai",
             status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                           : DiagnosticCode::UnsupportedSyntax);
    };
    if (at("FOREVER")) {
      requireExtendedWait();
      take();
      lock.wait = RowLockWait::Forever;
    } else {
      auto interval = std::to_string(ddlUnsignedInteger());
      if (at("SECONDS") || at("MILLISECONDS") || at("MICROSECONDS")) {
        requireExtendedWait();
        const auto unit = at("SECONDS") ? RowLockWaitUnit::Seconds :
            at("MILLISECONDS") ? RowLockWaitUnit::Milliseconds : RowLockWaitUnit::Microseconds;
        take();
        lock.explicitWait = RowLockDuration{std::move(interval), unit};
      } else {
        lock.waitSeconds = std::move(interval);
      }
    }
  }
  if (at("FOR") || at("NOWAIT") || at("WAIT") || at("SKIP"))
    fail(std::string(context_.options.extension == SqlExtension::Dameng ? "Dameng" : "Oracle") +
         " permits a single FOR UPDATE clause with a single wait option");
  lock.origin.end = previous().range.end;
  s.rowLocks.push_back(std::move(lock));
}
std::pair<std::string, int> OracleParser::binaryOperator() const {
  if (at("||"))
    return {"CONCAT", 80};
  if (at("LIKE2") || at("LIKE4") || at("LIKEC"))
    return {"LIKE", Parser::precedence("LIKE")};
  return Parser::binaryOperator();
}
bool OracleParser::customTableOption(ModelDdl &ddl) {
  CstSpanGuard cst(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  bool consumed = false;
  auto skipBalanced = [&] {
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
  };
  for (;;) {
    if (eat("PCTFREE") || eat("PCTUSED") || eat("INITRANS") || eat("MAXTRANS")) {
      (void)ddlUnsignedInteger();
      consumed = true;
    } else if (eat("LOGGING") || eat("NOLOGGING") || eat("CACHE") || eat("NOCACHE") ||
               eat("NOCOMPRESS") || eat("NOPARALLEL")) {
      consumed = true;
    } else if (eat("PARALLEL")) {
      if (current().kind == TokenKind::Number) (void)ddlUnsignedInteger();
      consumed = true;
    } else if (eat("COMPRESS")) {
      if (eat("BASIC")) {}
      else if (eat("FOR")) {
        if (eat("OLTP")) {}
        else if (eat("QUERY") || eat("ARCHIVE")) { (void)(eat("LOW") || eat("HIGH")); }
        else if (eat("DIRECT_LOAD") || eat("ALL")) { expect("OPERATIONS"); }
      }
      consumed = true;
    } else if (ddl.object != ObjectKind::MaterializedView && eat("TABLESPACE")) {
      (void)namePart();
      consumed = true;
    } else if (eat("SEGMENT")) {
      expect("CREATION");
      if (!eat("IMMEDIATE")) expect("DEFERRED");
      consumed = true;
    } else if (at("STORAGE") && at("(", 1)) {
      take();
      skipBalanced();
      consumed = true;
    } else {
      break;
    }
  }
  return consumed;
}
void OracleParser::customIndexTail(ModelDdl &d) {
  if (context_.options.extension != SqlExtension::None) return;
  if (d.oracleIndex && d.oracleIndex->bitmap && eat("FROM")) {
    do {
      (void)referencedName(NameCompletionKind::Table);
      if (!at(",") && !at("WHERE") && !at("LOCAL") && !at("GLOBAL") &&
          !at("TABLESPACE") && !at("LOGGING") && !at("NOLOGGING") &&
          !at("PCTFREE") && !at("INITRANS") && !at("PARALLEL") &&
          !at("NOPARALLEL") && !at("COMPRESS") && !at("NOCOMPRESS") &&
          !at("REVERSE") && !at("ONLINE") && !at("UNUSABLE") &&
          !at("VISIBLE") && !at("INVISIBLE") && nameToken()) {
        (void)namePart();
      }
    } while (eat(","));
    if (eat("WHERE")) (void)expression();
  }
  for (;;) {
    if (eat("LOCAL") || eat("GLOBAL") || eat("LOGGING") || eat("NOLOGGING") ||
        eat("NOCOMPRESS") || eat("NOPARALLEL") || eat("REVERSE") ||
        eat("ONLINE") || eat("UNUSABLE") || eat("VISIBLE") || eat("INVISIBLE")) {
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    } else if (eat("TABLESPACE")) {
      CstSpanGuard stCst(*this, cst::SyntaxKind::StorageClause, previous().range.begin);
      (void)namePart();
    } else if (eat("PCTFREE") || eat("INITRANS")) {
      CstSpanGuard optCst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      (void)ddlUnsignedInteger();
    } else if (eat("PARALLEL") || eat("COMPRESS")) {
      CstSpanGuard optCst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      if (current().kind == TokenKind::Number) (void)ddlUnsignedInteger();
    } else if (at("STORAGE") && at("(", 1)) {
      CstSpanGuard stCst(*this, cst::SyntaxKind::StorageClause, current().range.begin);
      take();
      expect("(");
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    } else {
      break;
    }
  }
}
} // namespace quesail::sql::compiler
