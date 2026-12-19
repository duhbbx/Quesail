#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace quesail::sql::compiler;

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

std::string pick(std::mt19937_64 &rng, const std::vector<std::string> &items) {
  std::uniform_int_distribution<std::size_t> dist(0, items.size() - 1);
  return items[dist(rng)];
}

std::string generateSelect(std::mt19937_64 &rng) {
  static const std::vector<std::string> kTables = {"users", "orders", "order_items", "products", "audit_logs"};
  static const std::vector<std::string> kCols = {"id", "name", "amount", "status", "created_at", "user_id"};
  static const std::vector<std::string> kOps = {"=", "<>", ">", ">=", "<", "<="};
  static const std::vector<std::string> kAggs = {"COUNT(*)", "SUM(amount)", "MAX(created_at)", "AVG(amount)"};

  std::uniform_int_distribution<int> colCountDist(1, 3);
  const int colCount = colCountDist(rng);
  std::string cols;
  for (int i = 0; i < colCount; ++i) {
    if (i > 0)
      cols += ", ";
    cols += (i == colCount - 1 && (rng() & 1)) ? pick(rng, kAggs) : pick(rng, kCols);
  }
  std::string sql = "SELECT " + cols + " FROM " + pick(rng, kTables);
  if (rng() & 1) {
    sql += " WHERE " + pick(rng, kCols) + " " + pick(rng, kOps) + " " +
           ((rng() & 1) ? std::to_string(rng() % 500) : "'val'");
  }
  if (rng() % 3 == 0)
    sql += " GROUP BY " + pick(rng, kCols);
  if (rng() & 1)
    sql += " ORDER BY " + pick(rng, kCols) + ((rng() & 1) ? " ASC" : " DESC");
  return sql + ";";
}

void testFormatterIdempotency() {
  const std::vector<Dialect> dialects = {
      Dialect::MySQL,
      Dialect::PostgreSQL,
      Dialect::Oracle,
      Dialect::SQLServer,
      Dialect::SQLite,
  };
  std::mt19937_64 rng(0x51A1C0DEULL);
  int checked = 0;
  for (int i = 0; i < 180; ++i) {
    const Dialect d = dialects[i % dialects.size()];
    const std::string sql = generateSelect(rng);
    const auto first = quesail::sql::cst::formatSqlPreferred(d, sql);
    if (!first.ok())
      continue;
    const auto second = quesail::sql::cst::formatSqlPreferred(d, first.sql);
    if (!second.ok())
      continue;
    require(first.sql == second.sql,
            "Formatter not idempotent (i=" + std::to_string(i) + "):\ninput:  " + sql +
                "\nfirst:  " + first.sql + "\nsecond: " + second.sql);
    ++checked;
  }
  require(checked >= 100, "Expected at least 100 idempotency checks, got " + std::to_string(checked));
}

void testCstTriviaPreservation() {
  const std::vector<std::pair<Dialect, std::string>> cases = {
      {Dialect::MySQL, "-- leading note\nSELECT id, name /* inline */ FROM users WHERE status = 'ok';\n"},
      {Dialect::PostgreSQL, "/* header block */\nSELECT amount FROM orders -- trailing order\nORDER BY id;\n"},
      {Dialect::SQLite, "-- sqlite query\nSELECT COUNT(*) /* total */ FROM items;\n"},
      {Dialect::Oracle, "/* oracle */\nSELECT id FROM employees -- emp\nWHERE id > 1;\n"},
  };
  for (const auto &entry : cases) {
    const auto cst = quesail::sql::cst::parseSqlCst(entry.first, entry.second);
    require(cst.green != nullptr && cst.green->toText() == entry.second,
            "CST parse was not lossless for: " + entry.second);
    const auto fmt = quesail::sql::cst::formatSqlCstPreservingTrivia(entry.first, entry.second);
    require(fmt.ok, "CST formatter failed for: " + entry.second);
    require(fmt.preservedComments >= 2, "Expected at least 2 preserved comments for: " + entry.second);
  }
}

void testDiagnosticSpanBounds() {
  const std::vector<std::string> adversarial = {
      "",
      "SELECT FROM WHERE ;;;",
      "SELECT 'unterminated",
      "SELECT \"unterminated",
      "/* unclosed comment",
      std::string(64, '(') + "SELECT 1",
      "SELECT N'你好世界' FROM 测试表 WHERE id = ",
      "\xff\xfeSELECT 1 FROM t",
  };
  const std::vector<Dialect> dialects = {Dialect::MySQL, Dialect::PostgreSQL, Dialect::SQLite, Dialect::SQLServer};
  for (Dialect d : dialects) {
    for (const auto &sql : adversarial) {
      const auto res = compile(d, sql);
      require(res != nullptr, "compile() returned null");
      for (const auto &diag : res->diagnostics) {
        require(diag.range.begin <= sql.size() && diag.range.end <= sql.size() &&
                    diag.range.begin <= diag.range.end,
                "Diagnostic range out of bounds for SQL of size " + std::to_string(sql.size()));
      }
      const auto cst = quesail::sql::cst::parseSqlCst(d, sql);
      require(cst.green != nullptr && cst.green->toText() == sql, "Adversarial CST round-trip mismatch");
    }
  }
}

} // namespace

int main() {
  try {
    testFormatterIdempotency();
    testCstTriviaPreservation();
    testDiagnosticSpanBounds();
    std::cout << "PASS: quesail-sql-property (idempotency, trivia preservation, span bounds)\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL: " << ex.what() << "\n";
    return 1;
  }
}
