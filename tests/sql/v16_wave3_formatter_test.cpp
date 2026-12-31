// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

void testDirtyStatementFormatting() {
  const std::string sql =
      "select   a,b   from   untouched_one;\n"
      "select   id,name,email   from   dirty_two   where   id=1 and active=true;\n"
      "select   c,d   from   untouched_three;\n"
      "select   e,f   from   untouched_four;\n";

  const std::size_t dirtyPos = sql.find("dirty_two");
  CHECK(dirtyPos != std::string::npos);

  FormatStyle style;
  style.keywordCase = KeywordCase::Upper;
  const auto res = formatDirtyStatementsOnly(
      Dialect::PostgreSQL,
      sql,
      {SourceRange{dirtyPos, dirtyPos + 9}},
      style);

  CHECK(res.ok);
  CHECK(res.formattedStatementCount == 1);
  CHECK(res.untouchedStatementCount == 3);
  CHECK(res.dirtyStatementIndices.size() == 1 && res.dirtyStatementIndices[0] == 1);
  // Untouched statements remain 100% byte-for-byte identical.
  CHECK(res.sql.find("select   a,b   from   untouched_one;") != std::string::npos);
  CHECK(res.sql.find("select   c,d   from   untouched_three;") != std::string::npos);
  CHECK(res.sql.find("select   e,f   from   untouched_four;") != std::string::npos);
  // Dirty statement was formatted with uppercase keywords.
  CHECK(res.sql.find("SELECT") != std::string::npos);
  CHECK(res.sql.find("FROM") != std::string::npos);

  std::cout << "[PASS] DirtyFormat: formatted=" << res.formattedStatementCount
            << " untouched=" << res.untouchedStatementCount << "\n";
}

void testThreeStateCommentAttachment() {
  const std::string sql =
      "-- leading comment before select\n"
      "SELECT id -- trailing comment on id\n"
      "FROM users;\n"
      "-- dangling trailing comment at EOF\n";
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};
  const auto rep = attachCommentsThreeState(pg, sql);
  CHECK(rep.comments.size() == 3);
  CHECK(rep.leadingCount == 1);
  CHECK(rep.trailingCount == 1);
  CHECK(rep.danglingCount == 1);

  CHECK(verifyCommentsPreserved(pg, sql, sql));
  CHECK(!verifyCommentsPreserved(pg, sql, "SELECT id FROM users;\n"));

  std::cout << "[PASS] CommentAttachment: leading=" << rep.leadingCount
            << " trailing=" << rep.trailingCount
            << " dangling=" << rep.danglingCount << "\n";
}

void testRepositoryStyleInference() {
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  const std::vector<std::string_view> lowerCorpus = {
      "select\n    id\n    , name\n    , email\nfrom users\nwhere active = true\n    and age > 18;\n",
      "select\n    order_id\n    , amount\nfrom orders\nwhere status = 'paid'\n    and total > 0;\n",
  };
  const auto infLower = inferFormatStyleFromCorpus(pg, lowerCorpus);
  CHECK(infLower.style.keywordCase == KeywordCase::Lower);
  CHECK(infLower.style.commaPosition == CommaPosition::Leading);
  CHECK(infLower.style.indentWidth == 4);
  CHECK(infLower.style.booleanOperatorPosition == BooleanOperatorPosition::Leading);
  CHECK(infLower.confidence > 0.9);
  CHECK(!infLower.jsonConfig.empty());

  const std::vector<std::string_view> upperCorpus = {
      "SELECT\n  id,\n  name,\n  email\nFROM users\nWHERE active = true;\n",
      "SELECT\n  id,\n  amount\nFROM orders\nWHERE total > 10;\n",
  };
  const auto infUpper = inferFormatStyleFromCorpus(pg, upperCorpus);
  CHECK(infUpper.style.keywordCase == KeywordCase::Upper);
  CHECK(infUpper.style.commaPosition == CommaPosition::Trailing);
  CHECK(infUpper.style.indentWidth == 2);
  CHECK(infUpper.confidence > 0.9);

  std::cout << "[PASS] StyleInference: lowerConf=" << infLower.confidence
            << " upperConf=" << infUpper.confidence << "\n";
}

void testOpenGaussFormattingIdempotency() {
  FormatOptions opts;
  opts.language.extension = SqlExtension::OpenGauss;
  opts.language.openGaussVersion = parseEngineVersion("5.0.3");
  FormatStyle style;
  style.keywordCase = KeywordCase::Upper;
  style.indentWidth = 2;

  struct FormatCase {
    std::string_view sql;
    bool isRoutine;
    std::vector<std::string_view> expected;
  };
  const std::vector<FormatCase> cases = {
      {"create or replace function public.audit_customers_trigger() returns trigger language plpgsql not fenced not shippable as $function$ begin return new; end; $function$;",
       true,
       {"NOT FENCED", "NOT SHIPPABLE"}},
      {"create large sequence if not exists public.seq_order_id increment by 1 start with 100 cache 20;",
       false,
       {"LARGE SEQUENCE"}},
      {"create incremental materialized view public.mv_orders as select order_id from public.orders;",
       false,
       {"INCREMENTAL MATERIALIZED VIEW"}},
      {"refresh incremental materialized view public.mv_orders;",
       false,
       {"INCREMENTAL MATERIALIZED VIEW"}},
      {"create table public.og_part (id bigint, dt date) partition by range (dt) (partition p1 values less than ('2026-01-01')) enable row movement;",
       false,
       {"ENABLE ROW MOVEMENT"}},
      {"create index idx_og_part on public.og_part (dt) local (partition p1 tablespace ts1);",
       false,
       {"LOCAL", "PARTITION"}},
      {"select id, level from emp start with parent_id is null connect by nocycle prior id = parent_id order siblings by id;",
       false,
       {"CONNECT BY NOCYCLE", "ORDER SIBLINGS BY"}},
      {"select * from orders partition (p_2025) where rownum <= 10;",
       false,
       {"PARTITION"}},
  };

  auto collapseWsUpper = [](std::string_view s) {
    std::string out;
    bool inWs = false;
    for (unsigned char ch : s) {
      if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
        if (!inWs && !out.empty()) out.push_back(' ');
        inWs = true;
      } else {
        out.push_back(ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : static_cast<char>(ch));
        inWs = false;
      }
    }
    return out;
  };
  for (const auto &c : cases) {
    const auto first = formatSql(Dialect::PostgreSQL, std::string(c.sql), style, opts);
    CHECK(first.ok());
    CHECK(!first.sql.empty());
    const std::string normalized = collapseWsUpper(first.sql);
    for (const auto kw : c.expected) {
      if (normalized.find(collapseWsUpper(kw)) == std::string::npos) {
        std::cerr << "Missing keyword [" << kw << "] in formatted SQL:\n" << first.sql << "\n";
        CHECK(false);
      }
    }
    const auto second = formatSql(Dialect::PostgreSQL, first.sql, style, opts);
    CHECK(second.ok());
    CHECK(second.sql == first.sql);
    if (c.isRoutine) {
      const auto parsed = compileRoutine(Dialect::PostgreSQL, first.sql, opts.language);
      CHECK(parsed.ok());
    } else {
      const auto parsed = compile(Dialect::PostgreSQL, first.sql, opts.language);
      CHECK(parsed && parsed->syntaxValid && parsed->diagnostics.empty());
    }
  }
  std::cout << "[PASS] OpenGaussFormatting: " << cases.size() << " cases formatted idempotently and reparsed cleanly\n";
}

} // namespace

int main() {
  testDirtyStatementFormatting();
  testThreeStateCommentAttachment();
  testRepositoryStyleInference();
  testOpenGaussFormattingIdempotency();
  std::cout << "ALL Wave 3A Formatting tests passed.\n";
  return 0;
}
