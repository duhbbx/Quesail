#include "frontends_mysql.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"

namespace quesail::sql::compiler {
std::pair<std::string, int> RisingWaveParser::binaryOperator() const {
  if (at("->") || at("->>") || at("#>") || at("#>>") || at("@>") || at("<@"))
    return {current().value, 70};
  return PostgresFamilyMixin<RisingWaveParser>::binaryOperator();
}

std::optional<ModelStatement> RisingWaveParser::dialectStatement() {
  if (at("EXPLAIN")) return DialectAstParser::parseDialectExplain(*this);
  if (at("DESCRIBE") || at("DESC") || at("SHOW")) return DialectAstParser::parseSession(*this);
  if (at("SET") && !at("TRANSACTION", 1) && !at("CONSTRAINTS", 1))
    return DialectAstParser::parseSession(*this);
  if (at("DECLARE")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if (at("CURSOR", i) && at("FOR", i + 1)) return DialectAstParser::parseSession(*this);
  }
  if (at("CREATE") || at("ALTER") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("SOURCE", off) || at("SINK", off) || at("SUBSCRIPTION", off) ||
        at("CONNECTION", off) || at("SECRET", off) ||
        at("FUNCTION", off) || at("USER", off) || at("ROLE", off))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CREATE") && at("INDEX", off)) {
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
        if (at("DISTRIBUTED", i) && at("BY", i + 1)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (at("CREATE") && at("TABLE", off)) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        const bool hasNext = cursor_ + i + 1 < tokens_.size();
        const bool hasNext2 = cursor_ + i + 2 < tokens_.size();
        if (((at("MAP", i) || at("STRUCT", i)) && at("<", i + 1)) ||
            (at("MAP", i) && hasNext && at("(", i + 1)) ||
            (at(",", i) && hasNext && at(")", i + 1)) ||
            (at("AS", i) && hasNext2 &&
             (tokens_[cursor_ + i + 1].kind == TokenKind::Word ||
              tokens_[cursor_ + i + 1].kind == TokenKind::Identifier) &&
             at("(", i + 2)) ||
            (at("AS", i) && at("PROCTIME", i + 1) && at("(", i + 2)) ||
            (at("ON", i) && at("CONFLICT", i + 1) && at("DO", i + 2) &&
             (at("UPDATE", i + 3) || at("NOTHING", i + 3) || at("OVERWRITE", i + 3))) ||
            at("CONNECTOR", i))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (at("ALTER") && (at("VIEW", off) || (at("MATERIALIZED", off) && at("VIEW", off + 1))))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CREATE") && (at("VIEW", off) || (at("MATERIALIZED", off) && at("VIEW", off + 1)))) {
      bool seenAs = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        const bool hasNext = cursor_ + i + 1 < tokens_.size();
        if (at("AS", i)) seenAs = true;
        if ((!seenAs && at("WITH", i) && hasNext && at("(", i + 1)) ||
            at("CORRESPONDING", i) ||
            (at("SESSION", i) && at("WITH", i + 1) && at("GAP", i + 2)) ||
            (at(")", i) && hasNext && at(".", i + 1)) ||
            at("MATCH_RECOGNIZE", i) || (at("CHANGELOG", i) && at("FROM", i + 1)) ||
            (at("DISTINCT", i) && at("ON", i + 1) && at("(", i + 2)) ||
            (at("ASOF", i) && (at("JOIN", i + 1) || at("LEFT", i + 1) || at("INNER", i + 1))) ||
            (at("FOR", i) && at("SYSTEM_TIME", i + 1) && at("AS", i + 2) && at("OF", i + 3)))
          return DialectAstParser::parseAdminDdl(*this);
        if ((at("FIRST_VALUE", i) || at("LAST_VALUE", i)) && hasNext && at("(", i + 1)) {
          int fd = 1;
          bool hasOrder = false;
          std::size_t j = i + 2;
          for (; cursor_ + j < tokens_.size() && !at(";", j) && fd > 0; ++j) {
            if (at("(", j)) ++fd;
            else if (at(")", j)) --fd;
            else if (fd == 1 && at("ORDER", j) && at("BY", j + 1)) hasOrder = true;
          }
          if (hasOrder && (cursor_ + j >= tokens_.size() || !at("OVER", j)))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
  }
  if (at("SELECT") || at("WITH")) {
    std::vector<std::pair<std::string, std::string>> qualifiedTables;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("FROM", i) || at("JOIN", i) || at(",", i)) && cursor_ + i + 3 < tokens_.size() &&
          (tokens_[cursor_ + i + 1].kind == TokenKind::Word || tokens_[cursor_ + i + 1].kind == TokenKind::Identifier) &&
          at(".", i + 2) &&
          (tokens_[cursor_ + i + 3].kind == TokenKind::Word || tokens_[cursor_ + i + 3].kind == TokenKind::Identifier)) {
        const auto schema = asciiUpper(tokens_[cursor_ + i + 1].value);
        const auto tbl = asciiUpper(tokens_[cursor_ + i + 3].value);
        for (const auto &[prevSchema, prevTbl] : qualifiedTables) {
          if (prevTbl == tbl && prevSchema != schema)
            return DialectAstParser::parseSession(*this);
        }
        qualifiedTables.emplace_back(schema, tbl);
      }
      if ((at("*", i) && at("EXCEPT", i + 1) && at("(", i + 2)) ||
          (at("LATERAL", i) && at("(", i + 1)) ||
          (at("MAP", i) && (at("(", i + 1) || at("<", i + 1))) ||
          (at("SESSION", i) && at("WITH", i + 1) && at("GAP", i + 2)) ||
          at("MATCH_RECOGNIZE", i) || (at("CHANGELOG", i) && at("FROM", i + 1)) ||
          (at("DISTINCT", i) && at("ON", i + 1) && at("(", i + 2)) ||
          (at("ARRAY_TRANSFORM", i) && at("(", i + 1)) ||
          (at("ASOF", i) && (at("JOIN", i + 1) || at("LEFT", i + 1) || at("INNER", i + 1))) ||
          (at("FOR", i) && at("SYSTEM_TIME", i + 1) && at("AS", i + 2) && at("OF", i + 3)))
        return DialectAstParser::parseSession(*this);
    }
  }
  return PostgresFamilyMixin<RisingWaveParser>::dialectStatement();
}

bool RisingWaveParser::customAliasBoundary() const {
  return at("EMIT") && at("ON", 1);
}

bool RisingWaveParser::customTableElement(ModelDdl &ddl) {
  if (!at("WATERMARK") || !at("FOR", 1)) return false;
  if (ddl.risingWaveWatermark)
    fail("the table already has a RisingWave watermark", DiagnosticCode::InvalidQueryShape);
  auto &watermark = ddl.risingWaveWatermark.emplace();
  watermark.origin.begin = take().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, watermark.origin.begin);
  expect("FOR");
  const auto column = namePart();
  watermark.column = canon(column);
  watermark.columnOrigin = column.range;
  expect("AS");
  watermark.expression = expression();
  requireScalar(watermark.expression);
  if (eat("WITH")) {
    expect("TTL");
    watermark.withTtl = true;
  }
  watermark.origin.end = previous().range.end;
  return true;
}

bool RisingWaveParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("APPEND")) return false;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  if (ddl.risingWaveAppendOnly) fail("duplicate RisingWave APPEND ONLY", DiagnosticCode::InvalidQueryShape);
  expect("ONLY");
  ddl.risingWaveAppendOnly = true;
  return true;
}

void RisingWaveParser::materializedViewQueryTail(ModelDdl &ddl) {
  if (!eat("EMIT")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
  expect("ON");
  if (eat("UPDATE")) {
    ddl.risingWaveEmit = RisingWaveEmit::OnUpdate;
    return;
  }
  expect("WINDOW");
  expect("CLOSE");
  ddl.risingWaveEmit = RisingWaveEmit::OnWindowClose;
}

void MaterializeParser::materializedViewOptions(ModelDdl &ddl) {
  if (!at("IN") && !at("WITH")) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  auto &view = ddl.materializeView.emplace();
  if (eat("IN")) {
    expect("CLUSTER");
    view.cluster = canon(namePart());
  }
  if (!eat("WITH")) return;
  expect("(");
  do {
    if (eat("ASSERT")) {
      expect("NOT");
      expect("NULL");
      if (view.assertNotNull.size() >= context_.options.limits.columnsPerQuery)
        fail("Materialize assertion count exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto column = namePart();
      view.assertNotNull.push_back({canon(column), column.range});
    } else {
      if (!view.partitionBy.empty()) fail("duplicate Materialize PARTITION BY", DiagnosticCode::InvalidQueryShape);
      expect("PARTITION");
      expect("BY");
      std::vector<NamePart> columns;
      columnList(columns);
      for (const auto &column : columns) view.partitionBy.push_back({canon(column), column.range});
    }
  } while (eat(","));
  expect(")");
}

void MaterializeParser::materializedViewQueryTail(ModelDdl &) {
  if (at("WITH")) fail("Materialize does not support WITH DATA on materialized views");
}
} // namespace quesail::sql::compiler
