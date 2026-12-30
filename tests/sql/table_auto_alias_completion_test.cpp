// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/completion.hpp"
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

using namespace quesail::sql::compiler;

namespace {

void check(bool cond, const char *msg, int line) {
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << msg << "\n";
    std::exit(1);
  }
}
#define CHECK(c) check((c), #c, __LINE__)

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;
  TableDefinition students;
  students.database = "learndoc";
  students.schema = "public";
  students.name = "students";
  students.columns = {{"id", ValueType::Integer}, {"name", ValueType::String}};
  cat.tables.push_back(students);

  TableDefinition orders;
  orders.database = "learndoc";
  orders.schema = "public";
  orders.name = "orders";
  orders.columns = {{"id", ValueType::Integer}, {"student_id", ValueType::Integer}};
  cat.tables.push_back(orders);

  TableDefinition isActive;
  isActive.database = "learndoc";
  isActive.schema = "public";
  isActive.name = "is_active";
  isActive.columns = {{"flag", ValueType::Boolean}};
  cat.tables.push_back(isActive);

  TableDefinition orderRule;
  orderRule.database = "learndoc";
  orderRule.schema = "public";
  orderRule.name = "order_rule";
  orderRule.columns = {{"id", ValueType::Integer}};
  cat.tables.push_back(orderRule);

  TableDefinition salesItems;
  salesItems.database = "learndoc";
  salesItems.schema = "public";
  salesItems.name = "sales_items";
  salesItems.columns = {{"id", ValueType::Integer}};
  cat.tables.push_back(salesItems);

  return cat;
}

const CompletionItem *findItem(const CompletionResult &res, std::string_view label) {
  for (const auto &it : res.items) {
    if (it.label == label) return &it;
  }
  return nullptr;
}

CompletionResult completeAtCaret(Dialect d,
                                 const MemoryCatalog &cat,
                                 std::string_view sqlWithPipe,
                                 CompletionOptions opts) {
  const auto pipe = sqlWithPipe.find('|');
  CHECK(pipe != std::string_view::npos);
  std::string sql(sqlWithPipe.substr(0, pipe));
  sql.append(sqlWithPipe.substr(pipe + 1));
  NameResolutionContext ctx;
  ctx.dialect = d;
  ctx.database = "learndoc";
  ctx.schema = "public";
  return completeSql(d, std::move(sql), pipe, &cat, ctx, std::move(opts));
}

} // namespace

int main() {
  const MemoryCatalog cat = makeCatalog();

  // 1. Default Off keeps table completion bare.
  {
    CompletionOptions opts;
    const auto res = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu|", opts);
    const auto *it = findItem(res, "students");
    CHECK(it != nullptr && it->insertText == "students" && it->selection == 0);
  }

  // 2. DBX repro: SHOW COLUMNS FROM / DESCRIBE / DDL / INSERT INTO must NEVER append alias even when AlwaysDmlSource.
  CompletionOptions always;
  always.autoTableAlias = AutoTableAliasMode::AlwaysDmlSource;
  for (const char *stmt : {
           "SHOW COLUMNS FROM stu|",
           "SHOW FULL COLUMNS FROM stu|",
           "SHOW FIELDS FROM stu|",
           "SHOW INDEX FROM stu|",
           "DESCRIBE stu|",
           "ALTER TABLE stu|",
           "DROP TABLE stu|",
           "TRUNCATE TABLE stu|",
           "INSERT INTO stu|",
       }) {
    const auto res = completeAtCaret(Dialect::MySQL, cat, stmt, always);
    const auto *it = findItem(res, "students");
    CHECK(it != nullptr);
    CHECK(it->insertText == "students");
    CHECK(it->selection == 0);
  }

  // 3. MySQL single-table DELETE FROM never appends alias; PG/Oracle/Db2 allow it in AlwaysDmlSource.
  {
    const auto myDel = completeAtCaret(Dialect::MySQL, cat, "DELETE FROM stu|", always);
    const auto *myIt = findItem(myDel, "students");
    CHECK(myIt != nullptr && myIt->insertText == "students" && myIt->selection == 0);

    for (Dialect d : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::Db2}) {
      const auto res = completeAtCaret(d, cat, "DELETE FROM stu|", always);
      const auto *it = findItem(res, "students");
      const std::string expected = (d == Dialect::PostgreSQL) ? "students s" : "\"students\" s";
      CHECK(it != nullptr && it->insertText == expected && it->selection == 1);
    }
  }

  // 4. JoinOnly vs AlwaysDmlSource.
  {
    CompletionOptions joinOnly;
    joinOnly.autoTableAlias = AutoTableAliasMode::JoinOnly;

    const auto single = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu|", joinOnly);
    const auto *sIt = findItem(single, "students");
    CHECK(sIt != nullptr && sIt->insertText == "students" && sIt->selection == 0);

    const auto joined = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM orders o JOIN stu|", joinOnly);
    const auto *jIt = findItem(joined, "students");
    CHECK(jIt != nullptr && jIt->insertText == "students s");
    CHECK(jIt->cursor == std::string("students ").size());
    CHECK(jIt->selection == 1);

    const auto commaJoin = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM orders o, stu|", joinOnly);
    const auto *cIt = findItem(commaJoin, "students");
    CHECK(cIt != nullptr && cIt->insertText == "students s" && cIt->selection == 1);
  }

  // 5. Already-aliased guard prevents double aliasing.
  {
    const auto r1 = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu| s WHERE s.id = 1", always);
    const auto *it1 = findItem(r1, "students");
    CHECK(it1 != nullptr && it1->insertText == "students" && it1->selection == 0);

    const auto r2 = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu| AS s", always);
    const auto *it2 = findItem(r2, "students");
    CHECK(it2 != nullptr && it2->insertText == "students" && it2->selection == 0);
  }

  // 6. Oracle suppresses AS keyword even when tableAliasUseAs = true.
  {
    CompletionOptions useAs = always;
    useAs.tableAliasUseAs = true;
    const auto myRes = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu|", useAs);
    const auto *myIt = findItem(myRes, "students");
    CHECK(myIt != nullptr && myIt->insertText == "students AS s");
    CHECK(myIt->cursor == std::string("students AS ").size() && myIt->selection == 1);

    const auto pgRes = completeAtCaret(Dialect::PostgreSQL, cat, "SELECT * FROM stu|", useAs);
    const auto *pgIt = findItem(pgRes, "students");
    CHECK(pgIt != nullptr && pgIt->insertText == "students AS s");

    const auto oraRes = completeAtCaret(Dialect::Oracle, cat, "SELECT * FROM stu|", useAs);
    const auto *oraIt = findItem(oraRes, "students");
    CHECK(oraIt != nullptr && oraIt->insertText == "\"students\" s");
    CHECK(oraIt->cursor == std::string("\"students\" ").size() && oraIt->selection == 1);
  }

  // 7. ShortPrefix style, uppercase, reserved keyword avoidance, and scope collision.
  {
    CompletionOptions shortUpper = always;
    shortUpper.tableAliasStyle = TableAliasStyle::ShortPrefix;
    shortUpper.tableAliasUppercase = true;
    const auto res = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM stu|", shortUpper);
    const auto *it = findItem(res, "students");
    CHECK(it != nullptr && it->insertText == "students ST" && it->selection == 2);

    // Reserved keyword avoidance: is_active -> "ia" (ok), order_rule -> "or" (reserved!) -> "ord"
    const auto kwRes = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM order_ru|", always);
    const auto *kwIt = findItem(kwRes, "order_rule");
    CHECK(kwIt != nullptr && kwIt->insertText == "order_rule ord" && kwIt->selection == 3);

    // Collision avoidance: "s" already taken -> "s2"
    const auto colRes = completeAtCaret(Dialect::MySQL, cat, "SELECT * FROM sales_items s JOIN stu|", always);
    const auto *colIt = findItem(colRes, "students");
    CHECK(colIt != nullptr && colIt->insertText == "students s2" && colIt->selection == 2);
  }

  // 8. UPDATE and MERGE INTO / USING allow aliases in AlwaysDmlSource.
  {
    const auto upd = completeAtCaret(Dialect::MySQL, cat, "UPDATE stu|", always);
    const auto *updIt = findItem(upd, "students");
    CHECK(updIt != nullptr && updIt->insertText == "students s");

    const auto mrg = completeAtCaret(Dialect::Oracle, cat, "MERGE INTO stu|", always);
    const auto *mrgIt = findItem(mrg, "students");
    CHECK(mrgIt != nullptr && mrgIt->insertText == "\"students\" s");
  }

  std::cout << "ALL table auto-alias completion tests passed.\n";
  return 0;
}
