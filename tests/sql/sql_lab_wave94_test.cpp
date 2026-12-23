// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void initDemoCatalog(sc::ScriptContext &ctx) {
  for (const char *ddl : {
      "CREATE TABLE demo.products (id BIGINT PRIMARY KEY, price NUMERIC(10,2));",
      "CREATE TABLE demo.orders (id BIGINT PRIMARY KEY, user_id BIGINT, status TEXT, total NUMERIC(10,2));",
      "CREATE TABLE demo.order_items (order_id BIGINT, product_id INT, quantity INT, unit_price NUMERIC(10,2));",
  }) {
    const auto c = sc::compile(sc::Dialect::PostgreSQL, ddl);
    if (!c || !c->ok()) {
      std::cerr << "FAIL [demo-ddl]: " << ddl << '\n';
      ++gFailures;
      continue;
    }
    for (const auto id : c->model.roots) (void)ctx.observe(c->model, id);
  }
}

void checkRoutineValid(std::string_view name, const std::string &sql, const sc::CatalogSnapshot *catalog,
                       bool roundTrip = false, std::string_view expectedSubstr = {}) {
  sc::LanguageOptions opts;
  sc::NameResolutionContext names;
  names.dialect = sc::Dialect::PostgreSQL;
  names.schema = "demo";
  const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, sql, opts, catalog, names);
  if (!rc.ok()) {
    std::cerr << "FAIL [routine:" << name << "]: "
              << (!rc.diagnostics.empty() ? rc.diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
    return;
  }
  if (roundTrip) {
    sc::ConversionOptions convOpts;
    convOpts.language = opts;
    convOpts.targetLanguage = opts;
    convOpts.catalog = catalog;
    convOpts.names = names;
    const auto conv = sc::convertSql(sc::Dialect::PostgreSQL, sc::Dialect::PostgreSQL, sql, convOpts);
    if (!conv.ok()) {
      std::cerr << "FAIL [convert:" << name << "]: "
                << (!conv.diagnostics.empty() ? conv.diagnostics.front().message : "not ok")
                << "\n  SQL: " << sql << '\n';
      ++gFailures;
      return;
    }
    if (!expectedSubstr.empty() && conv.sql.find(expectedSubstr) == std::string::npos) {
      std::cerr << "FAIL [convert-substr:" << name << "]: missing '" << expectedSubstr
                << "' in:\n" << conv.sql << '\n';
      ++gFailures;
    }
  }
}

void checkRoutineInvalid(std::string_view name, const std::string &sql, const sc::CatalogSnapshot *catalog) {
  sc::LanguageOptions opts;
  sc::NameResolutionContext names;
  names.dialect = sc::Dialect::PostgreSQL;
  names.schema = "demo";
  const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, sql, opts, catalog, names);
  if (rc.ok()) {
    std::cerr << "FAIL [routine-invalid:" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkOverlapsAndRangeTypes() {
  const auto pg = sc::Dialect::PostgreSQL;
  const auto none = sc::SqlExtension::None;

  // 5. Exact user OVERLAPS query
  const std::string userOverlaps = R"SQL(
SELECT *
FROM (
    SELECT 1 AS id, DATE '2024-01-01' AS s, DATE '2024-01-31' AS e
    UNION ALL
    SELECT 2, DATE '2024-01-15', DATE '2024-02-15'
) t
WHERE (s, e) OVERLAPS (DATE '2024-01-20', DATE '2024-01-25');
)SQL";
  checkValid("pg-user-overlaps", pg, none, userOverlaps);

  // Script check, formatting (lowercase overlaps -> OVERLAPS), and PG -> PG round-trip
  {
    const auto scRes = sc::checkSqlScript(pg, userOverlaps);
    if (!scRes.ok()) {
      std::cerr << "FAIL [pg-script-overlaps]: "
                << (!scRes.diagnostics.empty() ? scRes.diagnostics.front().message : "not ok") << '\n';
      ++gFailures;
    }
    const std::string lowerOverlaps =
        "SELECT * FROM (SELECT 1 AS id, DATE '2024-01-01' AS s, DATE '2024-01-31' AS e) t "
        "WHERE (s, e) overlaps (DATE '2024-01-20', DATE '2024-01-25');";
    const auto fmt = sc::formatSql(pg, lowerOverlaps);
    if (!fmt.ok() || !fmt.syntaxSupported || fmt.sql.find("OVERLAPS (") == std::string::npos) {
      std::cerr << "FAIL [pg-format-overlaps]: formatted=" << fmt.sql << '\n';
      ++gFailures;
    }
    sc::FormatStyle readable = sc::formatPreset("Readable");
    const auto fmtReadable = sc::formatSql(pg, lowerOverlaps, readable);
    if (!fmtReadable.ok() || fmtReadable.sql.find("OVERLAPS (") == std::string::npos) {
      std::cerr << "FAIL [pg-format-overlaps-readable]: formatted=" << fmtReadable.sql << '\n';
      ++gFailures;
    }
    const auto conv = sc::convertSql(pg, pg, userOverlaps);
    if (!conv.ok() || conv.sql.find("OVERLAPS") == std::string::npos) {
      std::cerr << "FAIL [pg-convert-overlaps]: "
                << (!conv.diagnostics.empty() ? conv.diagnostics.front().message : conv.sql) << '\n';
      ++gFailures;
    } else {
      checkValid("pg-convert-overlaps-recompile", pg, none, conv.sql);
    }
  }

  // OVERLAPS variants
  for (const auto &[name, sql] : std::initializer_list<std::pair<const char *, const char *>>{
           {"pg-overlaps-date-interval",
            "SELECT (DATE '2024-01-01', INTERVAL '10 days') OVERLAPS (DATE '2024-01-05', DATE '2024-01-20');"},
           {"pg-overlaps-ts-interval",
            "SELECT (TIMESTAMP '2024-01-01 08:00:00', TIMESTAMP '2024-01-01 12:00:00') "
            "OVERLAPS (TIMESTAMP '2024-01-01 11:00:00', INTERVAL '2 hours');"},
           {"pg-overlaps-tstz-interval",
            "SELECT (TIMESTAMPTZ '2024-01-01 08:00:00+00', TIMESTAMPTZ '2024-01-01 12:00:00+00') "
            "OVERLAPS (TIMESTAMPTZ '2024-01-01 11:00:00+00', INTERVAL '30 minutes');"},
           {"pg-overlaps-time-interval",
            "SELECT (TIME '09:00:00', TIME '12:00:00') OVERLAPS (TIME '11:30:00', INTERVAL '1 hour');"},
           {"pg-overlaps-row-ctor",
            "SELECT ROW(DATE '2024-01-01', DATE '2024-01-31') OVERLAPS ROW(DATE '2024-01-20', DATE '2024-01-25');"},
           {"pg-overlaps-not",
            "SELECT NOT (DATE '2024-01-01', DATE '2024-01-10') OVERLAPS (DATE '2024-01-20', DATE '2024-01-25');"},
           {"pg-overlaps-is-true",
            "SELECT (DATE '2024-01-01', DATE '2024-01-31') OVERLAPS (DATE '2024-01-20', DATE '2024-01-25') IS TRUE;"},
           {"pg-overlaps-nulls",
            "SELECT (NULL, DATE '2024-01-31') OVERLAPS (DATE '2024-01-15', NULL);"},
           {"pg-overlaps-proj-alias",
            "SELECT (s, e) OVERLAPS (DATE '2024-01-20', DATE '2024-01-25') AS is_overlap "
            "FROM (SELECT DATE '2024-01-01' AS s, DATE '2024-01-31' AS e) t;"},
           {"pg-overlaps-join-on",
            "SELECT * FROM (SELECT DATE '2024-01-01' AS s, DATE '2024-01-31' AS e) a "
            "JOIN (SELECT DATE '2024-01-15' AS s, DATE '2024-02-15' AS e) b ON (a.s, a.e) OVERLAPS (b.s, b.e);"},
       }) {
    checkValid(name, pg, none, sql);
  }

  // PostgreSQL-family OVERLAPS checks
  const std::string familyOverlaps =
      "SELECT (DATE '2024-01-01', DATE '2024-01-31') OVERLAPS (DATE '2024-01-20', DATE '2024-01-25');";
  checkValid("opengauss-overlaps", sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss, familyOverlaps);
  checkValid("cockroachdb-overlaps", sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb, familyOverlaps);
  checkValid("duckdb-overlaps", sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb, familyOverlaps);
  checkValid("timescaledb-overlaps", sc::Dialect::PostgreSQL, sc::SqlExtension::TimescaleDb, familyOverlaps);

  // Negative OVERLAPS checks
  checkInvalid("pg-overlaps-arity-3", pg, none,
               "SELECT (DATE '2024-01-01', DATE '2024-01-02', DATE '2024-01-03') "
               "OVERLAPS (DATE '2024-01-01', DATE '2024-01-02');");
  checkInvalid("pg-overlaps-scalar-left", pg, none,
               "SELECT DATE '2024-01-01' OVERLAPS (DATE '2024-01-01', DATE '2024-01-02');");
  checkInvalid("pg-overlaps-scalar-right", pg, none,
               "SELECT (DATE '2024-01-01', DATE '2024-01-02') OVERLAPS DATE '2024-01-01';");
  checkInvalid("pg-overlaps-non-temporal", pg, none, "SELECT (1, 2) OVERLAPS (3, 4);");
  checkInvalid("pg-overlaps-interval-first", pg, none,
               "SELECT (INTERVAL '1 day', DATE '2024-01-01') OVERLAPS (DATE '2024-01-01', DATE '2024-01-02');");
  checkInvalid("pg-overlaps-chained", pg, none,
               "SELECT (DATE '2024-01-01', DATE '2024-01-02') OVERLAPS "
               "(DATE '2024-01-01', DATE '2024-01-02') OVERLAPS (DATE '2024-01-01', DATE '2024-01-02');");

  // 6. Exact user CREATE TYPE price_range AS RANGE (subtype, subtype_diff) + full options + PG-family
  const std::string userRange = R"SQL(
CREATE TYPE price_range AS RANGE (
    subtype = numeric,
    subtype_diff = numeric_sub_float8
);
)SQL";
  checkValid("pg-user-price-range-diff", pg, none, userRange);
  {
    const auto fmt = sc::formatSql(pg, userRange);
    if (!fmt.ok() || !fmt.syntaxSupported || fmt.sql.find("RANGE") == std::string::npos) {
      std::cerr << "FAIL [pg-format-price-range]: " << fmt.sql << '\n';
      ++gFailures;
    }
    const auto fullRange =
        "CREATE TYPE demo.price_range AS RANGE ("
        "subtype = numeric, subtype_opclass = numeric_ops, collation = \"C\", "
        "canonical = price_canon, subtype_diff = numeric_sub_float8, "
        "multirange_type_name = demo.price_multirange);";
    checkValid("pg-full-price-range-options", pg, none, fullRange);
    const auto scRes = sc::checkSqlScript(pg,
        userRange +
        "CREATE TABLE t (id INT, pr price_range, PRIMARY KEY (id, pr WITHOUT OVERLAPS));\n"
        "DROP TYPE price_range;\n");
    if (!scRes.ok()) {
      std::cerr << "FAIL [pg-script-range-without-overlaps]: "
                << (!scRes.diagnostics.empty() ? scRes.diagnostics.front().message : "not ok") << '\n';
      ++gFailures;
    }
  }
  const std::string famRange =
      "CREATE TYPE price_range AS RANGE (subtype = numeric, subtype_diff = numeric_sub_float8);";
  checkValid("timescaledb-price-range", pg, sc::SqlExtension::TimescaleDb, famRange);
  checkValid("yugabytedb-price-range", pg, sc::SqlExtension::YugabyteDb, famRange);
  checkValid("opengauss-price-range", pg, sc::SqlExtension::OpenGauss, famRange);
}

void checkCheckNoInherit() {
  const auto pg = sc::Dialect::PostgreSQL;
  const auto none = sc::SqlExtension::None;

  const std::string userSql = R"SQL(
CREATE TABLE IF NOT EXISTS parent_tbl (
    id INT,
    CONSTRAINT no_direct_insert CHECK (false) NO INHERIT
);
)SQL";
  const auto compiled = sc::compile(pg, userSql);
  if (!compiled || !compiled->ok() || compiled->model.roots.empty()) {
    std::cerr << "FAIL [pg-check-no-inherit-user]: compile failed\n";
    ++gFailures;
  } else {
    const auto &stmt = compiled->model.at(compiled->model.roots.front() - 1);
    if (stmt.kind != sc::StatementKind::Create || !stmt.ddl || stmt.ddl->object != sc::ObjectKind::Table ||
        stmt.ddl->constraints.empty() || !stmt.ddl->constraints.front().postgres ||
        !stmt.ddl->constraints.front().postgres->noInherit.has_value()) {
      std::cerr << "FAIL [pg-check-no-inherit-ast]: expected Create Table with postgres->noInherit\n";
      ++gFailures;
    }
  }

  // Script check proving parent_tbl is registered in ScriptContext for child inheritance and queries
  {
    const auto scRes = sc::checkSqlScript(pg,
        userSql +
        "CREATE TABLE child_tbl () INHERITS (parent_tbl);\n"
        "INSERT INTO child_tbl (id) VALUES (1);\n"
        "SELECT id FROM parent_tbl;\n");
    if (!scRes.ok()) {
      std::cerr << "FAIL [pg-script-check-no-inherit]: "
                << (!scRes.diagnostics.empty() ? scRes.diagnostics.front().message : "not ok") << '\n';
      ++gFailures;
    }
  }

  // Format check (default and Readable presets, lowercase no inherit -> NO INHERIT)
  {
    const std::string lowerSql =
        "CREATE TABLE IF NOT EXISTS parent_tbl (\n"
        "    id INT,\n"
        "    CONSTRAINT no_direct_insert CHECK (false) no inherit\n"
        ");\n";
    const auto fmt = sc::formatSql(pg, lowerSql);
    if (!fmt.ok() || !fmt.syntaxSupported || fmt.sql.find("NO INHERIT") == std::string::npos) {
      std::cerr << "FAIL [pg-format-check-no-inherit]: " << fmt.sql << '\n';
      ++gFailures;
    }
    const auto fmtReadable = sc::formatSql(pg, lowerSql, sc::formatPreset("Readable"));
    if (!fmtReadable.ok() || fmtReadable.sql.find("NO INHERIT") == std::string::npos ||
        fmtReadable.sql.find('\n') == std::string::npos) {
      std::cerr << "FAIL [pg-format-check-no-inherit-readable]: " << fmtReadable.sql << '\n';
      ++gFailures;
    }
  }

  // PG -> PG round-trip conversion succeeds and preserves NO INHERIT; PG -> MySQL fails
  {
    const auto conv = sc::convertSql(pg, pg, userSql);
    if (!conv.ok() || conv.sql.find("NO INHERIT") == std::string::npos) {
      std::cerr << "FAIL [pg-convert-check-no-inherit]: "
                << (!conv.diagnostics.empty() ? conv.diagnostics.front().message : conv.sql) << '\n';
      ++gFailures;
    } else {
      checkValid("pg-convert-check-no-inherit-recompile", pg, none, conv.sql);
    }
    const auto convMySql = sc::convertSql(pg, sc::Dialect::MySQL, userSql);
    if (convMySql.ok()) {
      std::cerr << "FAIL [pg-to-mysql-check-no-inherit]: expected conversion error\n";
      ++gFailures;
    }
  }

  // Additional table-level, column-level, ALTER TABLE, and PG-family variants
  checkValid("pg-check-no-inherit-unnamed", pg, none,
             "CREATE TABLE t1 (id INT, CHECK (id > 0) NO INHERIT);");
  checkValid("pg-check-no-inherit-column", pg, none,
             "CREATE TABLE t2 (id INT CHECK (id > 0) NO INHERIT);");
  checkValid("pg-alter-check-no-inherit", pg, none,
             "ALTER TABLE parent_tbl ADD CONSTRAINT no_direct_insert CHECK (false) NO INHERIT;");
  checkValid("pg-alter-check-no-inherit-not-valid", pg, none,
             "ALTER TABLE parent_tbl ADD CONSTRAINT no_direct_insert CHECK (false) NO INHERIT NOT VALID;");
  checkValid("pg-check-no-inherit-not-valid", pg, none,
             "CREATE TABLE t3 (id INT, CONSTRAINT c CHECK (false) NO INHERIT NOT VALID);");
  {
    const auto isNotNull = sc::compile(pg, "CREATE TABLE t4 (id INT, CHECK (id IS NOT NULL) NO INHERIT);");
    if (!isNotNull || !isNotNull->ok() || isNotNull->model.roots.empty()) {
      std::cerr << "FAIL [pg-check-is-not-null-no-inherit]: compile failed\n";
      ++gFailures;
    } else {
      const auto &st = isNotNull->model.at(isNotNull->model.roots.front() - 1);
      if (st.kind != sc::StatementKind::Create || !st.ddl || st.ddl->constraints.empty() ||
          !st.ddl->constraints.front().postgres || !st.ddl->constraints.front().postgres->noInherit.has_value()) {
        std::cerr << "FAIL [pg-check-is-not-null-no-inherit-ast]: expected native Create with noInherit\n";
        ++gFailures;
      }
    }
  }
  checkValid("pg-table-not-null-col-no-inherit", pg, none,
             "CREATE TABLE t5 (id INT, NOT NULL id NO INHERIT);");
  checkValid("pg-table-named-not-null-col-no-inherit", pg, none,
             "CREATE TABLE t6 (a INT, CONSTRAINT nn NOT NULL a NO INHERIT);");
  checkValid("opengauss-check-no-inherit", pg, sc::SqlExtension::OpenGauss, userSql);
  checkValid("timescaledb-check-no-inherit", pg, sc::SqlExtension::TimescaleDb, userSql);
  checkValid("yugabytedb-check-no-inherit", pg, sc::SqlExtension::YugabyteDb, userSql);
}

void checkExcludeConstraints() {
  const auto pg = sc::Dialect::PostgreSQL;
  const auto none = sc::SqlExtension::None;

  const std::string userSql = R"SQL(
CREATE TABLE IF NOT EXISTS room_reservation (
    room   text NOT NULL,
    during tsrange NOT NULL,
    EXCLUDE USING gist (room WITH =, during WITH &&)
);
)SQL";
  const auto compiled = sc::compile(pg, userSql);
  if (!compiled || !compiled->ok() || compiled->model.roots.empty()) {
    std::cerr << "FAIL [pg-exclude-user]: "
              << (compiled && !compiled->diagnostics.empty() ? compiled->diagnostics.front().message : "compile failed") << '\n';
    ++gFailures;
  } else {
    const auto &stmt = compiled->model.at(compiled->model.roots.front() - 1);
    if (stmt.kind != sc::StatementKind::Create || !stmt.ddl || stmt.ddl->object != sc::ObjectKind::Table ||
        stmt.ddl->constraints.empty() || stmt.ddl->constraints.front().kind != sc::ConstraintKind::Exclude ||
        !stmt.ddl->constraints.front().postgres || !stmt.ddl->constraints.front().postgres->excludeClause.has_value()) {
      std::cerr << "FAIL [pg-exclude-ast]: expected Create Table with ConstraintKind::Exclude\n";
      ++gFailures;
    }
  }

  // Script check with INSERT and SELECT
  {
    const auto scRes = sc::checkSqlScript(pg,
        userSql +
        "INSERT INTO room_reservation (room, during) VALUES ('A', '[2024-01-01 09:00, 2024-01-01 10:00)');\n"
        "SELECT room, during FROM room_reservation;\n");
    if (!scRes.ok()) {
      std::cerr << "FAIL [pg-script-exclude]: "
                << (!scRes.diagnostics.empty() ? scRes.diagnostics.front().message : "not ok") << '\n';
      ++gFailures;
    }
  }

  // Format check (default and Readable presets, lowercase exclude -> EXCLUDE)
  {
    const std::string lowerSql =
        "CREATE TABLE IF NOT EXISTS room_reservation (\n"
        "    room   text NOT NULL,\n"
        "    during tsrange NOT NULL,\n"
        "    exclude using gist (room WITH =, during WITH &&)\n"
        ");\n";
    const auto fmt = sc::formatSql(pg, lowerSql);
    if (!fmt.ok() || !fmt.syntaxSupported || fmt.sql.find("EXCLUDE") == std::string::npos) {
      std::cerr << "FAIL [pg-format-exclude]: " << fmt.sql << '\n';
      ++gFailures;
    }
    const auto fmtReadable = sc::formatSql(pg, lowerSql, sc::formatPreset("Readable"));
    if (!fmtReadable.ok() || fmtReadable.sql.find("EXCLUDE") == std::string::npos ||
        fmtReadable.sql.find('\n') == std::string::npos) {
      std::cerr << "FAIL [pg-format-exclude-readable]: " << fmtReadable.sql << '\n';
      ++gFailures;
    }
  }

  // PG -> PG round-trip succeeds and preserves EXCLUDE USING gist; PG -> MySQL fails
  {
    const auto conv = sc::convertSql(pg, pg, userSql);
    if (!conv.ok() || conv.sql.find("EXCLUDE USING gist") == std::string::npos) {
      std::cerr << "FAIL [pg-convert-exclude]: "
                << (!conv.diagnostics.empty() ? conv.diagnostics.front().message : conv.sql) << '\n';
      ++gFailures;
    } else {
      checkValid("pg-convert-exclude-recompile", pg, none, conv.sql);
    }
    const auto convMySql = sc::convertSql(pg, sc::Dialect::MySQL, userSql);
    if (convMySql.ok()) {
      std::cerr << "FAIL [pg-to-mysql-exclude]: expected conversion error\n";
      ++gFailures;
    }
  }

  // Additional EXCLUDE variants
  checkValid("pg-exclude-full-options", pg, none,
             "CREATE TABLE bookings (room text, during tsrange, status text, note text, "
             "CONSTRAINT no_overlap EXCLUDE USING gist (room WITH =, during WITH &&) "
             "INCLUDE (note) WITH (fillfactor = 70) WHERE (status = 'active') DEFERRABLE INITIALLY DEFERRED);");
  checkValid("pg-exclude-no-using", pg, none,
             "CREATE TABLE t_ex1 (room text, EXCLUDE (room WITH =));");
  checkValid("pg-exclude-expr-elem", pg, none,
             "CREATE TABLE t_ex2 (room text, s timestamp, e timestamp, "
             "EXCLUDE USING gist (lower(room) WITH =, tsrange(s, e) WITH &&));");
  checkValid("pg-exclude-opclass", pg, none,
             "CREATE TABLE t_ex3 (room text, EXCLUDE USING gist (room gist_text_ops WITH =));");
  checkValid("pg-exclude-operator-qual", pg, none,
             "CREATE TABLE t_ex4 (room text, EXCLUDE USING gist (room WITH OPERATOR(pg_catalog.=)));");
  checkValid("pg-alter-add-exclude", pg, none,
             "ALTER TABLE room_reservation ADD CONSTRAINT no_overlap EXCLUDE USING gist (room WITH =, during WITH &&);");
  // Column literally named "exclude" still parses as a normal column
  {
    const auto colRes = sc::compile(pg, "CREATE TABLE t_col (exclude INT NOT NULL);");
    if (!colRes || !colRes->ok() || colRes->model.roots.empty()) {
      std::cerr << "FAIL [pg-column-named-exclude]: compile failed\n";
      ++gFailures;
    } else {
      const auto &st = colRes->model.at(colRes->model.roots.front() - 1);
      if (st.kind != sc::StatementKind::Create || !st.ddl || st.ddl->definitions.size() != 1 ||
          !st.ddl->constraints.empty()) {
        std::cerr << "FAIL [pg-column-named-exclude-ast]: expected 1 column and 0 constraints\n";
        ++gFailures;
      }
    }
  }
  // Negative: NOT VALID is rejected for EXCLUDE constraints
  checkInvalid("pg-alter-exclude-not-valid", pg, none,
               "ALTER TABLE room_reservation ADD CONSTRAINT no_overlap EXCLUDE USING gist (room WITH =) NOT VALID;");

  // PG-family dialects
  checkValid("opengauss-exclude", pg, sc::SqlExtension::OpenGauss, userSql);
  checkValid("yugabytedb-exclude", pg, sc::SqlExtension::YugabyteDb, userSql);
  checkValid("timescaledb-hyper-ex", pg, sc::SqlExtension::TimescaleDb,
             "CREATE TABLE hyper_ex ("
             "time BIGINT, "
             "device_id TEXT NOT NULL REFERENCES devices(device_id), "
             "sensor_1 NUMERIC NULL DEFAULT 1 CHECK (sensor_1 > 10), "
             "canceled boolean DEFAULT false, "
             "EXCLUDE USING btree (time WITH =, device_id WITH =) WHERE (not canceled));");
}

} // namespace

int main() {
  const auto pg = sc::Dialect::PostgreSQL;
  const auto none = sc::SqlExtension::None;

  // 1. PostgreSQL CREATE TYPE (range, base, shell) & ALTER TYPE SET (...)
  const std::string priceRange = R"SQL(
CREATE TYPE demo.price_range AS RANGE (
    subtype = numeric
);
)SQL";
  checkValid("pg-create-type-range", pg, none, priceRange);
  checkValid("pg-create-type-range-options", pg, none,
             "CREATE TYPE demo.price_range AS RANGE ("
             "subtype = numeric, subtype_opclass = numeric_ops, "
             "canonical = price_canon, subtype_diff = price_diff, "
             "multirange_type_name = demo.price_multirange);");
  checkValid("pg-create-type-shell", pg, none, "CREATE TYPE demo.shell_t;");
  checkValid("pg-create-type-base", pg, none,
             "CREATE TYPE demo.custom_t (INPUT = in_fn, OUTPUT = out_fn, INTERNALLENGTH = 16, PASSEDBYVALUE);");
  checkValid("pg-alter-type-set-storage", pg, none,
             "ALTER TYPE demo.custom_t SET (STORAGE = extended);");

  // Script check with declared range type used in table DDL
  {
    const auto res = sc::checkSqlScript(pg,
        "CREATE TYPE demo.price_range AS RANGE (subtype = numeric);\n"
        "CREATE TABLE demo.deals (id INT, price demo.price_range);\n");
    if (!res.ok()) {
      std::cerr << "FAIL [pg-script-range-type]: "
                << (!res.diagnostics.empty() ? res.diagnostics.front().message : "not ok") << '\n';
      ++gFailures;
    }
  }

  // Negative regression checks for native ENUM / composite validation
  checkInvalid("pg-enum-must-be-quoted", pg, none, "CREATE TYPE app.state AS ENUM (1);");
  checkInvalid("pg-composite-duplicate-field", pg, none, "CREATE TYPE app.address AS (code INT, code TEXT);");

  // 2. Standalone compile() and compileRoutine() + convertSql() for user's procedure
  sc::NameResolutionContext demoNames;
  demoNames.dialect = pg;
  demoNames.schema = "demo";
  sc::ScriptContext demoCatalog(pg, nullptr, demoNames);
  initDemoCatalog(demoCatalog);
  const std::string userProc = R"SQL(
CREATE OR REPLACE PROCEDURE demo.sp_create_order(
    p_user_id   BIGINT,
    p_product_id INT,
    p_quantity  INT,
    OUT p_order_id BIGINT
)
LANGUAGE plpgsql
AS $$
DECLARE
    v_price NUMERIC(10,2);
BEGIN
    SELECT price INTO v_price FROM demo.products WHERE id = p_product_id;
    IF v_price IS NULL THEN
        RAISE EXCEPTION '商品不存在: %', p_product_id;
    END IF;

    INSERT INTO demo.orders (user_id, status, total)
    VALUES (p_user_id, 'pending', v_price * p_quantity)
    RETURNING id INTO p_order_id;

    INSERT INTO demo.order_items (order_id, product_id, quantity, unit_price)
    VALUES (p_order_id, p_product_id, p_quantity, v_price);
END;
$$;
)SQL";
  checkValid("pg-standalone-create-procedure", pg, none, userProc);
  checkRoutineValid("pg-user-sp-create-order", userProc, &demoCatalog, true, "RETURNING \"id\" INTO \"p_order_id\"");

  // 3. RETURNING ... INTO [STRICT] across INSERT / ON CONFLICT / UPDATE / DELETE / MERGE / WITH / FUNCTION / DO
  checkRoutineValid("pg-insert-on-conflict-returning-into-strict",
      "CREATE OR REPLACE PROCEDURE demo.p_upsert(p_id INT, OUT v_id BIGINT, OUT v_total NUMERIC) "
      "LANGUAGE plpgsql AS $$ BEGIN "
      "INSERT INTO demo.orders (id, user_id, status, total) VALUES (p_id, 1, 'new', 10) "
      "ON CONFLICT (id) DO UPDATE SET total = EXCLUDED.total "
      "RETURNING id, total INTO STRICT v_id, v_total; END; $$;",
      &demoCatalog, true, "INTO STRICT \"v_id\", \"v_total\"");
  checkRoutineValid("pg-insert-returning-star-into-record",
      "CREATE OR REPLACE PROCEDURE demo.p_rec(p_id INT) LANGUAGE plpgsql AS $$ "
      "DECLARE v_rec RECORD; BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (p_id, 'new', 10) RETURNING * INTO v_rec; END; $$;",
      &demoCatalog);
  checkRoutineValid("pg-insert-returning-cols-into-record",
      "CREATE OR REPLACE PROCEDURE demo.p_rec2(p_id INT) LANGUAGE plpgsql AS $$ "
      "DECLARE v_rec RECORD; BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (p_id, 'new', 10) RETURNING id, total INTO v_rec; END; $$;",
      &demoCatalog);
  checkRoutineValid("pg-update-returning-into-strict",
      "CREATE OR REPLACE PROCEDURE demo.p_upd(INOUT x BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "UPDATE demo.orders SET total = total + 1 WHERE id = x RETURNING id INTO STRICT x; END; $$;",
      &demoCatalog, true, "RETURNING \"id\" INTO STRICT \"x\"");
  checkRoutineValid("pg-delete-returning-into",
      "CREATE OR REPLACE PROCEDURE demo.p_del(OUT y BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "DELETE FROM demo.orders WHERE id = 1 RETURNING id INTO y; END; $$;",
      &demoCatalog, true, "RETURNING \"id\" INTO \"y\"");
  checkRoutineValid("pg-merge-returning-into",
      "CREATE OR REPLACE PROCEDURE demo.p_mrg(p_id INT, OUT v_id BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "MERGE INTO demo.orders t USING (SELECT p_id AS id) s ON t.id = s.id "
      "WHEN MATCHED THEN UPDATE SET status = 'paid' RETURNING t.id INTO v_id; END; $$;",
      &demoCatalog);
  checkRoutineValid("pg-with-insert-returning-into",
      "CREATE OR REPLACE PROCEDURE demo.p_cte(OUT p_order_id BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "WITH src AS (SELECT 1 AS a) "
      "INSERT INTO demo.orders (user_id, status, total) SELECT a, 'new', 10 FROM src "
      "RETURNING id INTO p_order_id; END; $$;",
      &demoCatalog);
  checkRoutineValid("pg-function-returning-into-strict",
      "CREATE OR REPLACE FUNCTION demo.f1(p_id INT, OUT p_out BIGINT) RETURNS BIGINT LANGUAGE plpgsql AS $$ BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (p_id, 'new', 10) "
      "RETURNING id INTO STRICT p_out; END; $$;",
      &demoCatalog, true, "RETURNING \"id\" INTO STRICT \"p_out\"");
  checkRoutineValid("pg-do-delete-returning-into",
      "DO $$ DECLARE v_id BIGINT; BEGIN "
      "DELETE FROM demo.orders WHERE id = 1 RETURNING id INTO v_id; END; $$;",
      &demoCatalog);

  // 4. Negative checks for RETURNING ... INTO
  checkRoutineInvalid("pg-returning-count-mismatch",
      "CREATE OR REPLACE PROCEDURE demo.p_bad(OUT p_order_id BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (1, 'new', 10) "
      "RETURNING id, total INTO p_order_id; END; $$;",
      &demoCatalog);
  checkRoutineInvalid("pg-returning-undeclared-target",
      "CREATE OR REPLACE PROCEDURE demo.p_bad2() LANGUAGE plpgsql AS $$ BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (1, 'new', 10) "
      "RETURNING id INTO missing_var; END; $$;",
      &demoCatalog);
  // In PL/pgSQL, IN parameters are mutable local variables inside the procedure body.
  checkRoutineValid("pg-returning-in-param-target",
      "CREATE OR REPLACE PROCEDURE demo.p_ok_in(p_user_id BIGINT) LANGUAGE plpgsql AS $$ BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (1, 'new', 10) "
      "RETURNING id INTO p_user_id; END; $$;",
      &demoCatalog);
  checkRoutineInvalid("pg-returning-constant-target",
      "CREATE OR REPLACE PROCEDURE demo.p_bad4() LANGUAGE plpgsql AS $$ "
      "DECLARE c_id CONSTANT BIGINT := 0; BEGIN "
      "INSERT INTO demo.orders (user_id, status, total) VALUES (1, 'new', 10) "
      "RETURNING id INTO c_id; END; $$;",
      &demoCatalog);

  checkOverlapsAndRangeTypes();
  checkCheckNoInherit();
  checkExcludeConstraints();

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 94 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave94_test: all checks passed\n";
  return 0;
}
