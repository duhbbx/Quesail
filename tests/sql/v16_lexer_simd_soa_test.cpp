// SPDX-License-Identifier: Apache-2.0
#include "quesail/sql/simd_structural_index.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "quesail/sql/compiler/soa_token_stream.hpp"

#include <cassert>
#include <chrono>
#include <iostream>
#include <string>

using namespace quesail::sql;
using namespace quesail::sql::compiler;

int main() {
  // 1. Structural bitmask indexing across tricky quotes, comments, dollar-quotes, nested comments.
  const std::string pgScript =
      "SELECT 'a;b''c', $$hello;world$$, 1 -- line ; comment\n"
      "/* outer /* inner ; comment */ still comment */\n"
      "FROM users WHERE (id IN (1, 2, 3));\n"
      "SELECT name FROM orders;\n";
  const auto pgIdx = simd::buildStructuralIndex(pgScript, Dialect::PostgreSQL);
  assert(pgIdx.statements.size() == 2);
  assert(pgIdx.unmatchedOpens.empty());
  assert(pgIdx.unmatchedCloses.empty());
  assert(pgIdx.parenPairs.size() == 2);
  assert(pgIdx.lineStarts.size() == 5);
  assert(pgIdx.commentCount == 2);
  assert(pgIdx.stringLiteralCount == 2);

  // MySQL hash line comment + backtick identifier with semicolon
  const std::string myScript =
      "SELECT `a;b` FROM t # hash ; comment\n"
      "WHERE s = 'x\\';y';\n"
      "SELECT 2;\n";
  const auto myIdx = simd::buildStructuralIndex(myScript, Dialect::MySQL);
  assert(myIdx.statements.size() == 2);
  assert(myIdx.commentCount == 1);

  // Unmatched parenthesis tracking
  const auto badIdx = simd::buildStructuralIndex("SELECT ((1 + 2);", Dialect::PostgreSQL);
  assert(badIdx.unmatchedOpens.size() == 1);

  // 2. String interner & SoA token stream
  SqlStringInterner interner;
  const SymbolId s1 = interner.internFoldedUpper("orders");
  const SymbolId s2 = interner.internFoldedUpper("ORDERS");
  const SymbolId s3 = interner.internFoldedUpper("Orders");
  assert(s1 == s2 && s2 == s3);
  assert(interner.resolve(s1) == "ORDERS");

  const std::string sampleSql =
      "SELECT orders.id, orders.total_amount, users.name "
      "FROM orders INNER JOIN users ON orders.user_id = users.id "
      "WHERE orders.status = 'paid' AND orders.total_amount > 100 ORDER BY orders.id DESC LIMIT 50;";
  SqlStringInterner streamInterner;
  const auto soa = tokenizeToSoa(sampleSql, Dialect::PostgreSQL, streamInterner);
  assert(soa.size() > 20);
  const std::size_t approxAosBytes = soa.size() * sizeof(Token);
  assert(soa.byteFootprint() < approxAosBytes);

  // 3. O(1) first-char bucketed keyword classification check
  assert(isCoreReservedKeyword("SELECT"));
  assert(isCoreReservedKeyword("WHERE"));
  assert(isCoreReservedKeyword("GROUP"));
  assert(isCoreReservedKeyword("WITH"));
  assert(!isCoreReservedKeyword("CUSTOM_TABLE_XYZ"));
  assert(!isCoreReservedKeyword(""));
  assert(classifyDialectKeyword(Dialect::MySQL, "XOR") == KeywordTier::Reserved);
  assert(classifyDialectKeyword(Dialect::SQLServer, "TRUE") == KeywordTier::Unreserved);
  assert(keywordNeedsDelimiterInDialect(Dialect::PostgreSQL, "SELECT"));

  // 4. 4 MB throughput benchmark
  std::string bigSql;
  bigSql.reserve(4 * 1024 * 1024 + 4096);
  const std::string stmt = "SELECT u.id, u.email, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE o.status = 'paid' AND o.amount > 10;\n";
  while (bigSql.size() < 4 * 1024 * 1024) bigSql.append(stmt);

  const auto t0 = std::chrono::steady_clock::now();
  const auto bigIdx = simd::buildStructuralIndex(bigSql, Dialect::PostgreSQL);
  const auto t1 = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  const double mbps = (static_cast<double>(bigSql.size()) / (1024.0 * 1024.0)) / (ms / 1000.0);
  assert(bigIdx.statements.size() > 30000);

  std::cout << "[v16-1A] backend=" << bigIdx.backendName
            << " bytes=" << bigSql.size()
            << " stmts=" << bigIdx.statements.size()
            << " timeMs=" << ms
            << " throughputMBs=" << mbps
            << " soaBytes=" << soa.byteFootprint()
            << " estAosBytes=" << approxAosBytes
            << "\n";
  return 0;
}
