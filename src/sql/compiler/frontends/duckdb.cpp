#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace quesail::sql::compiler {

DuckDbParser::DuckDbParser(Compilation &c) : PostgreSQLParser(c) {
  hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool {
    return static_cast<const DuckDbParser &>(p).dialectRowSourceAhead();
  };
  hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable {
    return static_cast<DuckDbParser &>(p).dialectRowSource();
  };
}

bool DuckDbParser::dialectRowSourceAhead() const {
  return current().kind == TokenKind::String || (at("VALUES") && at("(", 1));
}

ModelTable DuckDbParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::TableSourceNode, current().range.begin);
  ModelTable source;
  if (at("VALUES") && at("(", 1)) {
    ModelStatement values;
    source.sourceRange.begin = values.origin.begin = current().range.begin;
    valueRows(values);
    values.origin.end = previous().range.end;
    source.query = storeQuery(std::move(values));
    if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    if (!source.alias.empty() && eat("(")) {
      do {
        const auto ca = namePart(true); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, ca.text, ca.quoted)); source.columnAliasOrigins.push_back(ca.range);
      } while (eat(","));
      expect(")");
    }
    source.sourceRange.end = previous().range.end;
    return source;
  }
  const auto tok = take();
  source.sourceRange = tok.range;
  setTableName(source, context_.dialect, {{tok.value, true, tok.range}});
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  return source;
}

std::optional<ModelStatement> DuckDbParser::dialectStatement() {
  if (at("USE")) {
    ModelStatement result;
    result.kind = StatementKind::Inspect;
    auto &inspection = result.inspection.emplace();
    inspection.kind = InspectionKind::Databases;
    take();
    const auto rawTarget = referencedName(NameCompletionKind::Relation);
    inspection.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
    inspection.target = canon(rawTarget);
    return result;
  }
  if (at("ATTACH") || at("DETACH") || at("INSTALL") || at("LOAD") ||
      at("PRAGMA") || at("CALL") || at("PREPARE") || at("DEALLOCATE") || at("EXECUTE") ||
      (at("SHOW") && (at("TABLES", 1) || at("ALL", 1) || at("DATABASES", 1) || at("SCHEMAS", 1) ||
                      at("FROM", 1) || (cursor_ + 1 < tokens_.size() &&
                      (tokens_[cursor_ + 1].kind == TokenKind::Word ||
                       tokens_[cursor_ + 1].kind == TokenKind::Identifier))))) {
    return DialectAstParser::parseSession(*this);
  }
  if (at("SET") && !at("TRANSACTION", 1) && !at("CONSTRAINTS", 1)) {
    bool hasCall = false;
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off)
      if (at("(", off)) { hasCall = true; break; }
    if (hasCall || !sessionStatementAhead()) return DialectAstParser::parseSession(*this);
  }
  if (at("RESET") && !sessionStatementAhead()) {
    return DialectAstParser::parseSession(*this);
  }
  if (at("CHECKPOINT")) return DialectAstParser::parseMaintenance(*this);
  if (at("COPY")) return DialectAstParser::parseDataTransfer(*this);
  if (at("EXPLAIN")) return DialectAstParser::parseDialectExplain(*this);
  if (at("MERGE")) {
    int pDepth = 0, usingCount = 0;
    bool updateNoSet = false;
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if (at("(", off)) ++pDepth;
      else if (at(")", off) && pDepth > 0) --pDepth;
      else if (pDepth == 0) {
        if (at("USING", off)) ++usingCount;
        if (at("RETURNING", off)) return DialectAstParser::parseExtendedUpdate(*this);
        if (at("THEN", off) && at("UPDATE", off + 1) && !at("SET", off + 2)) updateNoSet = true;
      }
    }
    if (usingCount >= 2 || updateNoSet) return DialectAstParser::parseExtendedUpdate(*this);
  }
  if (at("INSERT")) {
    if (at("OR", 1) && (at("REPLACE", 2) || at("IGNORE", 2)))
      return DialectAstParser::parseExtendedInsert(*this);
    for (std::size_t off = 1; cursor_ + off + 1 < tokens_.size() && !at(";", off); ++off) {
      if (at("SELECT", off) || at("VALUES", off)) break;
      if ((at("BY", off) && (at("NAME", off + 1) || at("POSITION", off + 1))) || at("DESCRIBE", off))
        return DialectAstParser::parseExtendedInsert(*this);
    }
    for (std::size_t off = 1; cursor_ + off + 3 < tokens_.size() && !at(";", off); ++off) {
      if (at("ON", off) && at("CONFLICT", off + 1) && at("DO", off + 2) && at("UPDATE", off + 3))
        return DialectAstParser::parseExtendedInsert(*this);
    }
  }
  if (at("CREATE")) {
    std::size_t tOff = (at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("TEMP", tOff) || at("TEMPORARY", tOff)) ++tOff;
    if (at("TABLE", tOff)) {
      const auto isIdTok = [&](std::size_t k) {
        return cursor_ + k < tokens_.size() &&
               (tokens_[cursor_ + k].kind == TokenKind::Word ||
                tokens_[cursor_ + k].kind == TokenKind::Identifier);
      };
      for (std::size_t off = tOff + 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
        if (at(",", off) && cursor_ + off + 1 < tokens_.size() && at(")", off + 1))
          return DialectAstParser::parseAdminDdl(*this);
        if (cursor_ + off + 5 < tokens_.size() && at("CHECK", off) && at("(", off + 1)) {
          int depth = 1;
          for (std::size_t k = off + 2; depth > 0 && cursor_ + k + 4 < tokens_.size() && !at(";", k); ++k) {
            if (at("(", k)) ++depth;
            else if (at(")", k)) --depth;
            else if (isIdTok(k) && at(".", k + 1) && isIdTok(k + 2) && at(".", k + 3) && isIdTok(k + 4))
              return DialectAstParser::parseAdminDdl(*this);
          }
        }
      }
    }
  }
  if ((at("ALTER") && (at("DATABASE", 1) || at("SCHEMA", 1)))) {
    return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("SELECT") || at("WITH")) {
    std::vector<bool> posStack;
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      const bool hasNext = cursor_ + off + 1 < tokens_.size();
      const auto isIdTok = [&](std::size_t k) {
        return cursor_ + k < tokens_.size() &&
               (tokens_[cursor_ + k].kind == TokenKind::Word ||
                tokens_[cursor_ + k].kind == TokenKind::Identifier);
      };
      if (isIdTok(off) && at(".", off + 1) && isIdTok(off + 2) && at(".", off + 3) &&
          isIdTok(off + 4) && at(".", off + 5) && isIdTok(off + 6))
        return DialectAstParser::parseSession(*this);
      const auto pd = posStack.size();
      const bool inPos = std::any_of(posStack.begin(), posStack.end(), [](bool b) { return b; });
      if (at("(", off)) {
        posStack.push_back(off >= 1 && at("POSITION", off - 1));
        if (hasNext && (at("SUMMARIZE", off + 1) || at("DESCRIBE", off + 1) || at("SHOW", off + 1) ||
                        at("PIVOT", off + 1) || at("UNPIVOT", off + 1) ||
                        (at("FROM", off + 1) && !(off >= 1 && at("TRIM", off - 1)))))
          return DialectAstParser::parseSession(*this);
        continue;
      }
      if (at(")", off)) {
        if (!posStack.empty()) posStack.pop_back();
        continue;
      }
      if (!nameCompletionProbe_ && pd > 0 && hasNext &&
          at("->", off) && tokens_[cursor_ + off + 1].kind != TokenKind::String &&
          (at(")", off - 1) || (off >= 2 && isIdTok(off - 1) && (at(",", off - 2) || at("(", off - 2)))))
        return DialectAstParser::parseSession(*this);
      if (hasNext && (at("EXCLUDE", off) || at("RENAME", off)) && at("(", off + 1)) {
        int ed = 1;
        for (std::size_t k = off + 2; ed > 0 && cursor_ + k + 4 < tokens_.size() && !at(";", k); ++k) {
          if (at("(", k)) ++ed;
          else if (at(")", k)) --ed;
          else if (isIdTok(k) && at(".", k + 1) && isIdTok(k + 2) && at(".", k + 3) && isIdTok(k + 4))
            return DialectAstParser::parseSession(*this);
        }
      }
      if (at("TABLESAMPLE", off) &&
          (at("RESERVOIR", off + 1) || (hasNext && tokens_[cursor_ + off + 1].kind == TokenKind::Number)))
        return DialectAstParser::parseSession(*this);
      if (hasNext && at("*", off) &&
          (at("LIKE", off + 1) || at("ILIKE", off + 1) || at("GLOB", off + 1) ||
           (at("SIMILAR", off + 1) && at("TO", off + 2)) ||
           (at("NOT", off + 1) && (at("LIKE", off + 2) || at("ILIKE", off + 2) ||
                                   at("GLOB", off + 2) ||
                                   (at("SIMILAR", off + 2) && at("TO", off + 3))))))
        return DialectAstParser::parseSession(*this);
      if (pd == 0 && at(",", off) &&
          (!hasNext || at("FROM", off + 1) || at("WHERE", off + 1) || at("GROUP", off + 1) ||
           at("ORDER", off + 1) || at("HAVING", off + 1) || at("LIMIT", off + 1) ||
           at(";", off + 1) || tokens_[cursor_ + off + 1].kind == TokenKind::End))
        return DialectAstParser::parseSession(*this);
      if (hasNext && at("ORDER", off) && at("BY", off + 1)) {
        int od = 0;
        for (std::size_t j = off + 2; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j) {
          if (at("(", j)) ++od;
          else if (at(")", j)) { if (od == 0) break; --od; }
          else if (od == 0 && (at("LIMIT", j) || at("OFFSET", j) || at("FETCH", j))) break;
          else if (od == 0 && tokens_[cursor_ + j].kind == TokenKind::Number && at("COLLATE", j + 1))
            return DialectAstParser::parseSession(*this);
        }
      }
      if (!inPos && hasNext && at("IN", off) && !at("(", off + 1) && !at("SELECT", off + 1))
        return DialectAstParser::parseSession(*this);
      if (!hasNext) break;
      if ((at("IN", off) && ((at("MAP", off + 1) && at("{", off + 2)) || at("[", off + 1))) ||
          (at("ASOF", off) && (at("JOIN", off + 1) || at("LEFT", off + 1) || at("RIGHT", off + 1) ||
                               at("INNER", off + 1) || at("SEMI", off + 1) || at("ANTI", off + 1))) ||
          (at("IN", off) && at("(", off + 1) && [&] {
            int p = 0;
            for (std::size_t j = off + 1; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j) {
              if (at("(", j)) ++p;
              else if (at(")", j)) { if (--p == 0) break; }
              else if (p == 1 && at(",", j) && at(")", j + 1)) return true;
            }
            return false;
          }()) ||
          (at("LIMIT", off) && [&] {
            int p = 0;
            for (std::size_t j = off + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
              if (at("(", j)) ++p;
              else if (at(")", j)) { if (p == 0) break; --p; }
              else if (p == 0 && (at("%", j) || at("PERCENT", j))) return true;
              else if (p == 0 && at("OFFSET", j)) break;
            }
            return false;
          }()))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("ALTER") && at("TABLE", 1)) {
    bool sawType = false;
    for (std::size_t off = 2; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if (at("TYPE", off)) sawType = true;
      if (((at("SET", off) || at("RESET", off)) && at("(", off + 1)) ||
          ((at("SET", off) || at("RESET", off)) && (at("PARTITIONED", off + 1) || at("SORTED", off + 1)) && at("BY", off + 2)) ||
          (at("USING", off) && at("COMPRESSION", off + 1)) ||
          (sawType && at("USING", off)) || at("DEFERRED", off) || at("IMMEDIATE", off))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("CREATE") || at("DROP")) {
    std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("PERSISTENT", off) || at("TEMPORARY", off) || at("TEMP", off)) ++off;
    while (at("SECURE", off) || at("RECURSIVE", off)) ++off;
    const bool dropMacroWithSig = at("DROP") && at("MACRO", off) && [&] {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("(", i)) return true;
      return false;
    }();
    if ((at("EXTERNAL", off) && at("RESOURCE", off + 1)) ||
        at("SECRET", off) || at("TYPE", off) || dropMacroWithSig ||
        (at("DROP") && at("FUNCTION", off) && at("TABLE", off + 1)) ||
        (at("CREATE") && at("TRIGGER", off)) ||
        (at("CREATE") && at("OR", 1) && at("REPLACE", 2) &&
         (at("SCHEMA", off) || at("SEQUENCE", off))) ||
        (at("CREATE") && (at("VIEW", off) || at("SEQUENCE", off)) && off > 1 &&
         (at("SECURE", off - 1) || at("TEMP", off - 1) || at("TEMPORARY", off - 1) ||
          (off > 2 && (at("SECURE", off - 2) || at("TEMP", off - 2) || at("TEMPORARY", off - 2)))))) {
      return DialectAstParser::parseAdminDdl(*this);
    }
    if (at("CREATE") && at("TABLE", off)) {
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if ((at("USING", i) && at("ICEBERG", i + 1)) || at("DEFERRED", i) || at("IMMEDIATE", i))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("CHECK", i) && at("(", i + 1)) {
          int cd = 1;
          bool hasPred = false;
          for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j) && cd > 0; ++j) {
            if (at("(", j)) ++cd;
            else if (at(")", j)) --cd;
            else if (at("=", j) || at("<>", j) || at("!=", j) || at("<", j) || at(">", j) ||
                     at("<=", j) || at(">=", j) || at("IS", j) || at("IN", j) || at("LIKE", j) ||
                     at("ILIKE", j) || at("BETWEEN", j) || at("AND", j) || at("OR", j) ||
                     at("NOT", j) || at("TRUE", j) || at("FALSE", j) || at("EXISTS", j) ||
                     at("SIMILAR", j))
              hasPred = true;
          }
          if (!hasPred) return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
    if (at("CREATE") && (at("MACRO", off) || at("FUNCTION", off))) {
      bool seenAs = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("AS", i)) seenAs = true;
        if ((!seenAs && (at("RETURNS", i) || at("STRUCT", i))) || (at("(", i) && at("FROM", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (at("CREATE") && at("VIEW", off)) {
      if (at("IF", off + 1) && at("NOT", off + 2) && at("EXISTS", off + 3))
        return DialectAstParser::parseAdminDdl(*this);
      bool seenAs = false;
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at("AS", i)) {
          seenAs = true;
          if (at("PIVOT", i + 1) || at("UNPIVOT", i + 1))
            return DialectAstParser::parseAdminDdl(*this);
        } else if (!seenAs && at("WITH", i) && at("(", i + 1)) {
          return DialectAstParser::parseAdminDdl(*this);
        } else if (seenAs && at("(", i) &&
                   (at("PIVOT", i + 1) || at("UNPIVOT", i + 1) ||
                    (at("FROM", i + 1) && !(i >= 1 && at("TRIM", i - 1))))) {
          return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
  }
  if (at("SUMMARISE"))
    fail("DuckDB spells this command SUMMARIZE, for example SUMMARIZE SELECT * FROM t");
  if (!at("SUMMARIZE") && !at("DESCRIBE") && !at("DESC"))
    return PostgreSQLParser::dialectStatement();

  ModelStatement result;
  result.kind = StatementKind::Inspect;
  auto &inspection = result.inspection.emplace();
  inspection.kind = at("SUMMARIZE") ? InspectionKind::DuckDbSummarize : InspectionKind::Describe;
  take();
  if (inspection.kind == InspectionKind::Describe && eat("ALL")) {
    (void)eat("TABLES");
    inspection.kind = InspectionKind::Tables;
    return result;
  }
  if (queryAhead() && !(at("TABLE") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)) {
    // Retain the input query as a child. Its CTEs, tables and expressions
    // belong to that scope, not to the fixed columns of the result.
    auto input = statement(true);
    if (input.kind != StatementKind::Select || input.ddl)
      fail("DuckDB inspection requires a query that produces rows", DiagnosticCode::InvalidQueryShape);
    result.source = storeQuery(std::move(input));
  } else {
    (void)eat("TABLE");
    if (current().kind == TokenKind::String) {
      const auto tok = take();
      inspection.targetOrigin = tok.range;
      inspection.target.push_back(canon(NamePart{tok.value, true, tok.range}));
    } else {
      if (completionNameAhead()) nameCompletionProbe_->duckDbInspectionSource = true;
      const auto rawTarget = referencedName(NameCompletionKind::Relation);
      inspection.targetOrigin = {rawTarget.front().range.begin, rawTarget.back().range.end};
      inspection.target = canon(rawTarget);
      if (inspection.target.size() > 3)
        fail("DuckDB inspection accepts at most catalog.schema.relation", DiagnosticCode::InvalidQueryShape);
    }
  }
  return result;
}

ExprId DuckDbParser::specializedValue() {
  if (at("TRY_CAST") && at("(", 1)) {
    const auto begin = take().range.begin;
    CstSpanGuard castGuard(*this, cst::SyntaxKind::CastExpression, begin);
    expect("(");
    return sqlServerConversion("TRY_CAST", begin);
  }
  if (at("*") && at("COLUMNS", 1) && at("(", 2)) {
    const auto starBegin = take().range.begin;
    const auto fn = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    if (cstRecorder_ && previous().range.end > starBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::DuckDbColumnsExpr, {starBegin, previous().range.end});
    return node(ExprKind::Call, {starBegin, previous().range.end}, {},
                 {{"COLUMNS", false, fn.range}}, std::move(args));
  }
  if (at("#") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number) {
    const auto begin = take().range.begin;
    const auto num = take();
    return node(ExprKind::Parameter, {begin, num.range.end}, "#" + num.value, {}, {});
  }
  if (at("@")) {
    const auto begin = take().range.begin;
    const auto operand = expression(100);
    return node(ExprKind::Unary, {begin, previous().range.end}, "@", {}, {operand});
  }
  if (current().kind == TokenKind::Parameter && current().value == "?") {
    const auto tok = take();
    return node(ExprKind::Parameter, tok.range, tok.value, {}, {});
  }
  if (at(":") && cursor_ + 1 < tokens_.size() &&
      (tokens_[cursor_ + 1].kind == TokenKind::Word ||
       tokens_[cursor_ + 1].kind == TokenKind::Identifier ||
       tokens_[cursor_ + 1].kind == TokenKind::Number ||
       (tokens_[cursor_ + 1].kind == TokenKind::Parameter && tokens_[cursor_ + 1].value == "?"))) {
    const auto begin = take().range.begin;
    const auto name = take();
    return node(ExprKind::Parameter, {begin, name.range.end}, ":" + name.value, {}, {});
  }
  const bool mapPrefix = at("MAP") && at("{", 1);
  if (!mapPrefix && !at("{")) return PostgreSQLParser::specializedValue();
  const auto begin = current().range.begin;
  if (mapPrefix) take();
  expect("{");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("{")) ++depth;
    else if (at("}")) --depth;
    take();
  }
  return node(ExprKind::String, {begin, previous().range.end}, mapPrefix ? "MAP{}" : "{}", {}, {});
}

bool DuckDbParser::customTableElement(ModelDdl &d) {
  if (!Parser::nameToken() || !at("AS", 1) || !at("(", 2)) return false;
  BasicColumnSpec<std::string, std::vector<std::string>> col;
  const auto colName = namePart();
  col.name = canon(colName);
  col.origin.begin = colName.range.begin;
  expect("AS");
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) --depth;
    take();
  }
  col.origin.end = previous().range.end;
  d.definitions.push_back(std::move(col));
  return true;
}

bool DuckDbParser::alterDialectDdl(ModelStatement &s, ModelDdl &d) {
  if (d.object != ObjectKind::Table) return false;
  const bool dottedRename = at("RENAME") && (at(".", 2) || ((at("COLUMN", 1) || at("TO", 1)) && at(".", 3)));
  if (!dottedRename) {
    if (!at("ADD") && !at("DROP")) return false;
    std::size_t off = 1;
    if (at("COLUMN", off)) ++off;
    else if (at("ADD")) return false;
    if (at("IF", off)) {
      ++off;
      if (at("NOT", off)) ++off;
      if (at("EXISTS", off)) ++off;
    }
    if (!at(".", off + 1)) return false;
  }
  CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, current().range.begin);
  DialectAstParser::parseAlterDialectDdl(*this, s, d);
  return true;
}

std::pair<std::string, int> DuckDbParser::binaryOperator() const {
  if (at("//")) return {"//", 90};
  if (at("**")) return {"^", 95};
  if (at("^@")) return {"^@", 70};
  if (at("==")) return {"=", Parser::precedence("=")};
  return PostgreSQLParser::binaryOperator();
}

ExprId DuckDbParser::postfix(ExprId base) {
  for (;;) {
    if (at("!")) {
      const auto tok = take();
      base = node(ExprKind::Unary, {astExpr(base).origin.begin, tok.range.end}, "!", {}, {base});
      continue;
    }
    if (at("*") && at("*", 1) && tokens_[cursor_].range.end == tokens_[cursor_ + 1].range.begin) {
      take(); take();
      const auto rhs = expression(96);
      base = node(ExprKind::Binary, {astExpr(base).origin.begin, previous().range.end}, "^", {}, {base, rhs});
      continue;
    }
    break;
  }
  base = PostgreSQLParser::postfix(base);
  while (at(".") && cursor_ + 1 < tokens_.size() &&
         (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
         astExpr(base).kind != ExprKind::Name) {
    const auto begin = astExpr(base).origin.begin;
    take();
    auto field = namePart(true);
    if (cstRecorder_ && field.range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::PostgresCompositeFieldExpr, {begin, field.range.end});
    base = node(ExprKind::PostgresCompositeField, {begin, field.range.end}, {}, {field}, {base});
    base = PostgreSQLParser::postfix(base);
  }
  return base;
}

bool DuckDbParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0) || !at("(")) return false;
  const auto name = asciiUpper(type.name.front());
  if ((name == "VARCHAR" || name == "TEXT" || name == "STRING") &&
      cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String && at(")", 2)) {
    CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
    expect("(");
    take();
    expect(")");
    type.origin.end = previous().range.end;
    return true;
  }
  if (name != "MAP" && name != "STRUCT" && name != "ROW" && name != "UNION" &&
      name != "LIST" && name != "ENUM") return false;
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
  expect("(");
  if (name == "ENUM") {
    while (!at(")") && current().kind != TokenKind::End) {
      if (current().kind != TokenKind::String)
        fail("expected DuckDB ENUM string literal");
      auto tok = take();
      type.arguments.push_back({tok.kind, std::move(tok.value)});
      if (!eat(",")) break;
    }
    expect(")");
    return true;
  }
  auto s = std::make_shared<typename BasicTypeSpec<std::vector<std::string>>::Structured>();
  s->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  s->olapDialect = SqlExtension::DuckDb;
  if (name == "MAP") {
    s->fields.push_back(typeSpec());
    expect(",");
    s->fields.push_back(typeSpec());
  } else if (name == "LIST") {
    s->fields.push_back(typeSpec());
  } else if (!at(")")) {
    do {
      if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) {
        auto fieldName = namePart(true);
        s->names.push_back({canonicalIdentifier(context_.dialect, fieldName.text, fieldName.quoted)});
      }
      s->fields.push_back(typeSpec());
    } while (eat(","));
  }
  type.structured = std::move(s);
  expect(")");
  return true;
}

std::optional<TypeResolution> resolveDuckDbNumericType(const BasicTypeSpec<std::vector<std::string>> &syntax) {
  if (syntax.name.size() != 1 || !syntax.modifiers.empty()) return {};
  const auto name = asciiUpper(syntax.name.front());
  constexpr std::pair<std::string_view, int> integerTypes[] = {
      {"TINYINT", 8}, {"INT1", 8}, {"SMALLINT", 16}, {"INT2", 16}, {"SHORT", 16},
      {"INTEGER", 32}, {"INT", 32}, {"INT4", 32}, {"SIGNED", 32},
      {"BIGINT", 64}, {"INT8", 64}, {"LONG", 64}, {"HUGEINT", 128}, {"INT128", 128},
      {"UTINYINT", -8}, {"UINT8", -8}, {"USMALLINT", -16}, {"UINT16", -16},
      {"UINTEGER", -32}, {"UINT32", -32}, {"UBIGINT", -64}, {"UINT64", -64},
      {"UHUGEINT", -128}, {"UINT128", -128}};
  TypeResolution result;
  auto &type = result.type;
  type.arrayDimensions = syntax.arrayDimensions;
  for (const auto &[spelling, bits] : integerTypes) {
    if (name != spelling) continue;
    type.family = TypeFamily::Integer;
    type.bits = std::abs(bits);
    type.unsignedInteger = bits < 0;
    if (!syntax.arguments.empty()) result.error = "DuckDB integer types do not accept length parameters";
    return result;
  }
  const auto argument = [&](std::size_t index) {
    if (index >= syntax.arguments.size() || syntax.arguments[index].kind != TokenKind::Number) return -1;
    const auto &text = syntax.arguments[index].value;
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? value : -1;
  };
  if (name == "FLOAT" || name == "REAL" || name == "FLOAT4" || name == "DOUBLE" || name == "FLOAT8") {
    type.family = TypeFamily::Floating;
    type.bits = name == "DOUBLE" || name == "FLOAT8" ? 64 : 32;
    if (!syntax.arguments.empty()) {
      const auto precision = argument(0);
      if (name != "FLOAT" || syntax.arguments.size() != 1 || precision < 1 || precision > 53)
        result.error = "DuckDB accepts binary precision 1 to 53 only on FLOAT";
      else if (precision > 24) type.bits = 64;
    }
    return result;
  }
  if (name != "DECIMAL" && name != "NUMERIC") return {};
  type.family = TypeFamily::Decimal;
  type.precision = syntax.arguments.empty() ? 18 : argument(0);
  type.scale = syntax.arguments.empty() ? 3 : syntax.arguments.size() == 1 ? 0 : argument(1);
  if (syntax.arguments.size() > 2 || *type.precision < 1 || *type.precision > 38 ||
      *type.scale < 0 || *type.scale > *type.precision)
    result.error = "DuckDB DECIMAL needs precision 1 to 38 and scale from 0 to its precision";
  return result;
}

namespace {
bool numeric(const SqlType &type) {
  return !type.arrayDimensions && type.opaqueName.empty() &&
      (type.family == TypeFamily::Integer || type.family == TypeFamily::Decimal ||
       type.family == TypeFamily::Floating);
}
bool integerLiteralFits(const ModelStatement &query, ExprId id, const SqlType &target) {
  if (!target.bits || *target.bits > 64 || !target.unsignedInteger) return false;
  const auto *value = &query.expressions.at(id);
  const bool negative = value->kind == ExprKind::Unary && value->value == "-";
  if (negative) value = &query.expressions.at(value->operands.front());
  if (value->kind != ExprKind::Number || (negative && *target.unsignedInteger)) return false;
  std::uint64_t magnitude = 0;
  const auto end = value->value.data() + value->value.size();
  const auto converted = std::from_chars(value->value.data(), end, magnitude);
  if (converted.ec != std::errc{} || converted.ptr != end) return false;
  const auto digits = *target.bits - !*target.unsignedInteger;
  if (digits == 64) return true;
  const auto limit = std::uint64_t{1} << digits;
  return magnitude < limit || (negative && magnitude == limit);
}
}

SqlType inferDuckDbDivision(const ModelStatement &query, const ModelExpression &expression,
                            SqlType left, SqlType right, std::optional<bool> integerDivision) {
  const bool explicitInteger = expression.value == "//";
  if (expression.value == "/" && integerDivision == false &&
      left.family == TypeFamily::Interval && !left.arrayDimensions && numeric(right)) return left;
  if (left.family == TypeFamily::Null) left = right;
  if (right.family == TypeFamily::Null) right = left;
  if (!numeric(left) || !numeric(right)) return {};
  if (left.family == TypeFamily::Integer && right.family == TypeFamily::Integer) {
    if (!explicitInteger && !integerDivision.has_value()) return {};
    if (explicitInteger || *integerDivision) {
      if (left.bits != right.bits || left.unsignedInteger != right.unsignedInteger) {
        if (integerLiteralFits(query, expression.operands.at(0), right)) return right;
        if (integerLiteralFits(query, expression.operands.at(1), left)) return left;
      }
      if (!left.bits || !right.bits || !left.unsignedInteger || left.unsignedInteger != right.unsignedInteger)
        return {};
      return *left.bits >= *right.bits ? left : right;
    }
  }
  SqlType result;
  result.family = TypeFamily::Floating;
  const auto floatingBits = [](const SqlType &type) {
    return type.family == TypeFamily::Floating ? type.bits.value_or(64) : 0;
  };
  const auto bits = std::max(floatingBits(left), floatingBits(right));
  result.bits = bits ? bits : 64;
  return result;
}

} // namespace quesail::sql::compiler
