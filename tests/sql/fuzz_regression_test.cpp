#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#undef assert
#define assert(cond)                                                                               \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

void exerciseInput(Dialect dialect, LanguageOptions lang, Dialect target, const std::string &sql) {
  (void)compile(dialect, sql, lang);

  const auto cst = quesail::sql::cst::parseSqlCst(dialect, sql, lang);
  assert(cst.green != nullptr);
  assert(cst.green->toText() == sql);

  const auto formatted = quesail::sql::cst::formatSqlCstPreservingTrivia(dialect, sql);
  if (formatted.ok)
    assert(formatted.sql.size() <= 4 * 1024 * 1024);

  (void)completeSql(dialect, sql, sql.size() / 2);

  ConversionOptions convOpts;
  convOpts.language = lang;
  convOpts.mode = ConversionMode::Portable;
  (void)convertSql(dialect, target, sql, convOpts);
}

void testPathologicalSamples() {
  const std::vector<std::string> samples = {
      "",
      "   \t\r\n  ",
      ";;;;;;;",
      "'unclosed single quote '' still unclosed",
      "\"unclosed double quote \"\" still unclosed",
      "`unclosed backtick `` still unclosed",
      "[unclosed bracket ]] still unclosed",
      "/* unclosed block comment /* nested /* forever",
      "-- trailing comment without newline",
      "$tag$ unclosed dollar quote $$ $tag",
      "$$nested $a$ quote$$",
      std::string(200, '(') + "SELECT 1" + std::string(190, ')'),
      std::string("a\0b SELECT 1 FROM t\0;", 21),
      "\xff\xfe\xfdSELECT 1\x80\xbf FROM t;",
      "SELECT ((((((((((1+2*3/4%5||6",
      "WITH RECURSIVE cte AS (SELECT 1 UNION ALL SELECT cte FROM cte) SELECT",
      "SELECT * FROM JSON_TABLE(doc, '$.items[*]' COLUMNS(",
      "CREATE TABLE t (id INT PRIMARY KEY, CHECK ((a > 1",
      "CREATE OR REPLACE PROCEDURE p(x IN OUT NOCOPY) AS BEGIN IF a THEN WHILE b LOOP",
      "MERGE INTO target USING src ON (1=1) WHEN MATCHED THEN UPDATE SET a=",
      "SELECT 1 UNION ALL SELECT 2 INTERSECT SELECT 3 EXCEPT",
      "ALTER TABLE \"sch\".\"tbl\" MODIFY COLUMN \"c\" STORAGE(",
      "SELECT CAST(NULL AS VARCHAR2(4000 BYTE)) FROM DUAL CONNECT BY LEVEL <=",
      "SELECT /* c1 */ a /* c2 */ , -- line\n b FROM t WHERE",
      "1e99999999999999999999999999999999999999 + 0xFFFFFFFFFFFFFFFFFFFF",
      "SELECT a->'$.x[0]' ->> '$.y' #>> '{a,b}' FROM jsonb_tbl",
      "DELIMITER //\nCREATE PROCEDURE p() BEGIN SELECT 1//",
      "EXPLAIN ANALYZE VERBOSE SELECT SUM(x) OVER (PARTITION BY y ORDER BY z ROWS BETWEEN UNBOUNDED",
      "PIVOT (SUM(amt) FOR yr IN (2024, 2025",
  };

  struct TargetSpec {
    Dialect dialect;
    LanguageOptions lang;
    Dialect convertTo;
  };
  const std::vector<TargetSpec> specs = {
      {Dialect::MySQL, {}, Dialect::PostgreSQL},
      {Dialect::PostgreSQL, {}, Dialect::MySQL},
      {Dialect::Oracle, {}, Dialect::PostgreSQL},
      {Dialect::Oracle, [] { LanguageOptions o; o.extension = SqlExtension::Dameng; return o; }(), Dialect::PostgreSQL},
      {Dialect::SQLServer, {}, Dialect::PostgreSQL},
      {Dialect::SQLite, {}, Dialect::MySQL},
  };

  for (const auto &sql : samples) {
    for (const auto &spec : specs)
      exerciseInput(spec.dialect, spec.lang, spec.convertTo, sql);
  }
}

void testDeterministicMutations() {
  const std::vector<std::string> seeds = {
      "SELECT u.id, COUNT(*) FROM users u JOIN orders o ON o.user_id = u.id GROUP BY u.id;",
      "CREATE TABLE orders (id BIGINT PRIMARY KEY, total DECIMAL(12,2) NOT NULL, note VARCHAR(64));",
      "CREATE VIEW v_top AS WITH c AS (SELECT id, total FROM orders WHERE total > 10) SELECT * FROM c;",
      "MERGE INTO dst USING src ON (dst.id = src.id) WHEN MATCHED THEN UPDATE SET dst.v = src.v;",
      "CREATE OR REPLACE TRIGGER trg_audit AFTER INSERT ON orders FOR EACH ROW BEGIN NULL; END;",
  };
  static constexpr Dialect kDialects[] = {
      Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLServer, Dialect::SQLite,
  };

  uint32_t rng = 0x51A7F00Du;
  const auto nextRand = [&]() -> uint32_t {
    rng = rng * 1664525u + 1013904223u;
    return rng;
  };
  static constexpr char kAlphabet[] =
      "SELECT FROM WHERE JOIN ON ()[]{},.;'\"`$-/*+=<>!01abcXYZ\n\t ";

  for (int iter = 0; iter < 150; ++iter) {
    std::string mutated = seeds[nextRand() % seeds.size()];
    const int edits = 1 + static_cast<int>(nextRand() % 4);
    for (int e = 0; e < edits; ++e) {
      const uint32_t op = nextRand() % 4;
      if (op == 0 && !mutated.empty()) {
        mutated.erase(nextRand() % mutated.size(), 1);
      } else if (op == 1 && !mutated.empty()) {
        mutated[nextRand() % mutated.size()] = kAlphabet[nextRand() % (sizeof(kAlphabet) - 1)];
      } else if (op == 2) {
        const std::size_t pos = mutated.empty() ? 0 : nextRand() % (mutated.size() + 1);
        mutated.insert(pos, 1, kAlphabet[nextRand() % (sizeof(kAlphabet) - 1)]);
      } else if (mutated.size() > 2) {
        const std::size_t cut = nextRand() % mutated.size();
        mutated.resize(cut);
      }
    }
    const Dialect dialect = kDialects[nextRand() % 5];
    const Dialect target = kDialects[(static_cast<std::size_t>(dialect) + 1) % 5];
    LanguageOptions lang;
    if (dialect == Dialect::Oracle && (iter % 2 == 0))
      lang.extension = SqlExtension::Dameng;
    exerciseInput(dialect, lang, target, mutated);
  }
}

} // namespace

int main() {
  testPathologicalSamples();
  testDeterministicMutations();
  std::cout << "SQL fuzz regression checks passed cleanly.\n";
  return 0;
}
