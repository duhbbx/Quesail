#include "frontends.hpp"

namespace quesail::sql::compiler {
bool ClickHouseParser::scalarWithAhead() const {
  if (!nameToken()) return true;
  if (at("AS", 1) && at("(", 2)) return false;
  if (!at("(", 1)) return true;
  // Preserve named CTE column lists, but parse f(x) AS alias as a call.
  auto part = std::size_t{2};
  while (cursor_ + part < tokens_.size()) {
    const auto kind = tokens_[cursor_ + part].kind;
    if (kind != TokenKind::Identifier && kind != TokenKind::Word) break;
    ++part;
    if (!at(",", part)) break;
    ++part;
  }
  return !(at(")", part) && at("AS", part + 1) && at("(", part + 2));
}

bool ClickHouseParser::dialectRowSourceAhead() const {
  return at("MERGE") && at("(", 1);
}

TableSource ClickHouseParser::dialectRowSource() {
  TableSource source;
  source.name.push_back(namePart(true));
  const auto begin = source.name.front().range.begin;
  expect("(");
  const auto text = [&]() {
    if (current().kind != TokenKind::String)
      fail("merge expects a quoted table pattern, optionally preceded by a quoted database name");
    auto token = take();
    return node({ExprKind::String, token.range, std::move(token.value), {}, {}});
  };
  ClickHouseMergeSource merge;
  merge.tablePattern = text();
  if (eat(",")) {
    merge.database = merge.tablePattern;
    merge.tablePattern = text();
  }
  expect(")");
  merge.origin = {begin, previous().range.end};
  source.clickHouseMerge = merge;
  source.alias = alias(true);
  source.range = {begin, previous().range.end};
  return source;
}
} // namespace quesail::sql::compiler
