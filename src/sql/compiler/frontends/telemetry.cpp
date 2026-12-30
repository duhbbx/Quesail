#include "frontends_mysql.hpp"
#include "frontends_oracle.hpp"
#include "frontends_timeseries.hpp"
#include "frontends_postgres.hpp"
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {

void TdengineParser::tableStorePrefix(ModelDdl &ddl) {
  if (at("STABLE")) ddl.tdengineSuperTable = true;
}

bool TdengineParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("TAGS")) return false;
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, previous().range.begin);
  if (!ddl.tdengineTags.empty()) fail("duplicate TDengine TAGS clause");
  ddl.tdengineSuperTable = true;
  expect("(");
  do {
    if (ddl.tdengineTags.size() >= context_.options.limits.columnsPerQuery)
      fail("TDengine tag limit exceeded", DiagnosticCode::ResourceLimit);
    ddl.tdengineTags.push_back(columnSpec());
  } while (eat(","));
  expect(")");
  return true;
}

bool TdengineParser::createDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table || ddl.tdengineSuperTable || !eat("USING")) return false;
  const auto begin = previous().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::DialectClause, begin);
  ddl.likeTable = canon(referencedName(NameCompletionKind::Table));
  auto &subtable = ddl.tdengineSubtable.emplace();
  if (at("(")) {
    std::vector<NamePart> cols;
    columnList(cols);
    for (const auto &col : cols) subtable.columns.push_back(canon(col));
  }
  expect("TAGS");
  expect("(");
  do {
    if (subtable.values.size() >= context_.options.limits.columnsPerQuery)
      fail("TDengine tag value limit exceeded", DiagnosticCode::ResourceLimit);
    const auto value = expression();
    requireScalar(value);
    subtable.values.push_back(value);
  } while (eat(","));
  expect(")");
  if (!subtable.columns.empty() && subtable.columns.size() != subtable.values.size())
    fail("TDengine tag column and value counts differ", DiagnosticCode::InvalidQueryShape);
  subtable.origin = {begin, previous().range.end};
  return true;
}

TdengineDuration TdengineParser::duration(bool positive) {
  const auto token = current();
  if (token.kind != TokenKind::Duration) fail("expected a TDengine duration such as 10m");
  const auto amountEnd = token.value.find_first_not_of("0123456789");
  if (amountEnd == std::string::npos || amountEnd + 1 != token.value.size() ||
      std::string_view("buasmhdwnqy").find(token.value.back()) == std::string_view::npos)
    fail("unknown TDengine duration unit");
  std::uint64_t amount = 0;
  const auto result = std::from_chars(token.value.data(), token.value.data() + amountEnd, amount);
  if (result.ec != std::errc{} || (positive && amount == 0))
    fail("invalid TDengine duration value", DiagnosticCode::InvalidQueryShape);
  take();
  return {amount, token.value.back(), token.range};
}

bool TdengineParser::nameToken() const {
  return !(at("INTERVAL") && at("(", 1)) && Parser::nameToken();
}

void TdengineParser::beforeSelectOrder(ModelStatement &query) {
  if (!at("INTERVAL") && !(at("PARTITION") && at("BY", 1))) return;
  const auto begin = current().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::TdengineWindowClause, begin);
  auto &window = query.mutExt().tdengineWindow.emplace();
  if (eat("PARTITION")) {
    expect("BY");
    do {
      if (window.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("TDengine window partition limit exceeded", DiagnosticCode::ResourceLimit);
      const auto key = expression();
      requireScalar(key);
      window.keys.push_back(key);
    } while (eat(","));
  }
  if (eat("INTERVAL")) {
    expect("(");
    window.interval = duration(true);
    if (eat(",")) window.offset = duration(false);
    expect(")");
    if (eat("SLIDING")) {
      expect("(");
      window.sliding = duration(true);
      expect(")");
    }
    if (eat("FILL")) {
      expect("(");
      if (current().kind != TokenKind::Word) fail("expected a TDengine FILL mode");
      const auto mode = asciiUpper(current().value);
      if (mode != "NONE" && mode != "NULL" && mode != "NULL_F" && mode != "PREV" &&
          mode != "NEXT" && mode != "LINEAR" && mode != "VALUE" && mode != "VALUE_F")
        fail("unknown TDengine FILL mode");
      window.fillMode = mode;
      take();
      if (mode == "VALUE" || mode == "VALUE_F") {
        expect(",");
        do {
          if (window.fillValues.size() >= context_.options.limits.columnsPerQuery)
            fail("TDengine FILL value limit exceeded", DiagnosticCode::ResourceLimit);
          const auto value = expression();
          requireScalar(value);
          window.fillValues.push_back(value);
        } while (eat(","));
      }
      expect(")");
    }
  }
  window.origin = {begin, previous().range.end};
}

ExprId TdengineParser::specializedValue() {
  if (at("_WSTART") || at("_WEND") || at("_WDURATION")) {
    const auto token = take();
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, token.range);
    return node(ExprKind::Call, token.range, "KEYWORD",
                 {{asciiUpper(token.value), false, token.range}}, {});
  }
  return 0;
}

void TdengineParser::pagination(ModelStatement &query) {
  limitOffset(query, true, false);
}

bool IoTDbTableParser::nameToken() const {
  return Parser::nameToken() || at("TIME") || at("VALUE") || at("MODEL");
}

std::optional<IoTDbColumnRole> IoTDbTableParser::columnRole() {
  if (eat("TAG")) return IoTDbColumnRole::Tag;
  if (eat("ATTRIBUTE")) return IoTDbColumnRole::Attribute;
  if (eat("TIME")) return IoTDbColumnRole::Time;
  if (eat("FIELD")) return IoTDbColumnRole::Field;
  return {};
}

bool IoTDbTableParser::customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (!(at("TAG") || at("ATTRIBUTE") || at("TIME"))) return false;
  column.iotDbRole = columnRole();
  const auto where = previous().range;
  const auto type = column.iotDbRole == IoTDbColumnRole::Time ? "TIMESTAMP" : "STRING";
  pushTypeName(column.type, context_.dialect, type, false);
  column.type.origin = where;
  return true;
}

bool IoTDbTableParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &column) {
  if (const auto role = columnRole()) {
    if (column.iotDbRole) fail("duplicate IoTDB column role");
    column.iotDbRole = role;
    return true;
  }
  if (!eat("COMMENT")) return false;
  if (column.comment) fail("duplicate IoTDB column comment");
  if (current().kind != TokenKind::String) fail("IoTDB column comment requires a string");
  column.comment = take().value;
  return true;
}

bool IoTDbTableParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (eat("COMMENT")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (ddl.tableComment) fail("duplicate IoTDB table comment");
    if (current().kind != TokenKind::String) fail("IoTDB table comment requires a string");
    ddl.tableComment = take().value;
    return true;
  }
  if (!at("WITH") || !at("(", 1)) return false;
  if (ddl.hasExt<IoTDbTtl>()) fail("duplicate IoTDB table property clause");
  const auto begin = take().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, begin);
  expect("(");
  expect("TTL");
  expect("=");
  auto &ttl = ddl.emplaceExt<IoTDbTtl>();
  if (eat("DEFAULT")) ttl.kind = IoTDbTtlKind::Default;
  else {
    ttl.kind = IoTDbTtlKind::Milliseconds;
    ttl.milliseconds = ddlUnsignedInteger();
    if (ttl.milliseconds > std::numeric_limits<std::int64_t>::max())
      fail("IoTDB TTL must fit in a nonnegative INT64", DiagnosticCode::InvalidQueryShape);
  }
  expect(")");
  ttl.origin = {begin, previous().range.end};
  return true;
}

void IoTDbTableParser::pagination(ModelStatement &query) {
  limitOffset(query, false, true);
}

} // namespace quesail::sql::compiler
