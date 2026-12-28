// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;

int gFailures = 0;

void fail(std::string_view name, const std::string &reason) {
  std::cerr << "FAIL [" << name << "]: " << reason << '\n';
  ++gFailures;
}

std::string diagText(const std::vector<sc::Diagnostic> &diags) {
  std::string out;
  for (const auto &d : diags) out += " | " + d.message;
  return out;
}

void expect(bool cond, std::string_view name, const std::string &reason) {
  if (!cond) fail(name, reason);
}

void expectRoutineError(std::string_view name, const std::string &sql, sc::DiagnosticCode expected,
                        sc::SqlExtension ext = sc::SqlExtension::None) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, sql, opts);
  if (rc.ok()) {
    fail(name, "expected routine error, but succeeded: " + sql);
    return;
  }
  bool matched = false;
  for (const auto &d : rc.diagnostics) {
    if (d.code == expected) matched = true;
  }
  if (!matched) {
    fail(name, "expected diagnostic code mismatch; got:" + diagText(rc.diagnostics));
  }
}

} // namespace

int main() {
  const std::string kSysdateSql =
      "CREATE OR REPLACE FUNCTION mysql.\"sysdate\"(integer DEFAULT 0)\n"
      " RETURNS timestamp without time zone\n"
      " LANGUAGE c\n"
      " STABLE\n"
      "AS '$libdir/orafce', $function$sysdate$function$";

  // 1. Exact user SQL through compileRoutine, compile, checkSqlScript, formatSql, convertSql, CST, outline
  {
    const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(rc.ok(), "sysdate-routine-ok", diagText(rc.diagnostics));
    expect(rc.model.postgresBody == sc::PostgresRoutineBody::External, "sysdate-body-external", "expected External");
    expect(rc.model.postgresExternal.has_value(), "sysdate-ext-present", "expected postgresExternal");
    if (rc.model.postgresExternal) {
      expect(rc.model.postgresExternal->language == "c", "sysdate-lang-c", rc.model.postgresExternal->language);
      expect(rc.model.postgresExternal->definition == "$libdir/orafce", "sysdate-def",
             rc.model.postgresExternal->definition);
      expect(rc.model.postgresExternal->linkSymbol == std::optional<std::string>("sysdate"),
             "sysdate-sym", "expected linkSymbol sysdate");
    }
    expect(rc.model.volatility == "STABLE", "sysdate-volatility", rc.model.volatility);
    expect(rc.model.parameters.size() == 1, "sysdate-param-count", std::to_string(rc.model.parameters.size()));
    const auto sig = sc::routineSignature(rc.model);
    expect(sig.minArguments == 0 && sig.maxArguments == 1, "sysdate-arity",
           "min=" + std::to_string(sig.minArguments) + " max=" + std::to_string(sig.maxArguments));
    const auto dumped = sc::dumpRoutineModel(rc);
    expect(dumped.find("\"postgresBody\":\"external\"") != std::string::npos, "sysdate-dump-body", dumped);
    expect(dumped.find("\"linkSymbol\":\"sysdate\"") != std::string::npos, "sysdate-dump-sym", dumped);
  }
  {
    const auto c = sc::compile(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(c && c->diagnostics.empty(), "sysdate-compile-ok", c ? diagText(c->diagnostics) : "null");
  }
  {
    const auto s1 = sc::checkSqlScript(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(s1.diagnostics.empty(), "sysdate-script-alone", diagText(s1.diagnostics));
    const auto s2 = sc::checkSqlScript(sc::Dialect::PostgreSQL,
                                       kSysdateSql + ";\nSELECT mysql.sysdate(), mysql.sysdate(6);");
    expect(s2.diagnostics.empty(), "sysdate-script-call", diagText(s2.diagnostics));
  }
  {
    const auto fmt = sc::formatSql(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(fmt.ok(), "sysdate-format-ok", diagText(fmt.diagnostics));
    expect(fmt.sql.find("'$libdir/orafce'") != std::string::npos, "sysdate-format-lib", fmt.sql);
    expect(fmt.sql.find("$function$sysdate$function$") != std::string::npos, "sysdate-format-fn", fmt.sql);
    const auto re = sc::compileRoutine(sc::Dialect::PostgreSQL, fmt.sql);
    expect(re.ok(), "sysdate-format-recompile", diagText(re.diagnostics));
  }
  {
    const std::string kNoDefaultC =
        "CREATE OR REPLACE FUNCTION mysql.\"sysdate\"(integer) "
        "RETURNS timestamp without time zone LANGUAGE c STABLE "
        "AS '$libdir/orafce', $function$sysdate$function$";
    const auto conv = sc::convertSql(sc::Dialect::PostgreSQL, sc::Dialect::PostgreSQL, kNoDefaultC);
    expect(conv.ok(), "sysdate-convert-pg-ok", diagText(conv.diagnostics));
    const auto re = sc::compileRoutine(sc::Dialect::PostgreSQL, conv.sql);
    expect(re.ok(), "sysdate-convert-pg-recompile", diagText(re.diagnostics));
    expect(re.model.postgresExternal && re.model.postgresExternal->linkSymbol == "sysdate",
           "sysdate-convert-pg-sym", conv.sql);
    const auto toMySql = sc::convertSql(sc::Dialect::PostgreSQL, sc::Dialect::MySQL, kNoDefaultC);
    expect(!toMySql.ok(), "sysdate-convert-mysql-rejected", "expected PG->MySQL conversion rejection");
  }
  {
    const auto parsed = cst::parseSqlCst(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(parsed.green != nullptr, "sysdate-cst-green", "null green tree");
    expect(parsed.green && !parsed.green->hasErrors, "sysdate-cst-no-errors", "CST hasErrors");
    if (parsed.green) {
      expect(parsed.green->toText() == kSysdateSql, "sysdate-cst-lossless", "CST text mismatch");
    }
  }
  {
    const auto out = sc::outlineSql(sc::Dialect::PostgreSQL, kSysdateSql);
    expect(!out.roots.empty(), "sysdate-outline-nonempty", "outline empty");
  }

  // 2. Clause order, quoting, and language permutations
  const std::vector<std::pair<std::string_view, std::string>> permutations = {
      {"perm-as-before-lang-corpus",
       "CREATE OR REPLACE FUNCTION mysql.\"sysdate\"(integer DEFAULT 0) "
       "RETURNS timestamp without time zone "
       "AS '$libdir/orafce', $function$sysdate$function$ "
       "LANGUAGE c STABLE PARALLEL SAFE COST 10"},
      {"perm-single-quoted-link-sym",
       "CREATE OR REPLACE FUNCTION mysql.sysdate(integer DEFAULT 0) "
       "RETURNS timestamp without time zone AS '$libdir/orafce', 'sysdate' LANGUAGE c"},
      {"perm-c-single-arg",
       "CREATE OR REPLACE FUNCTION ext.helper() RETURNS void AS '$libdir/ext' LANGUAGE c"},
      {"perm-internal-strict",
       "CREATE FUNCTION my_int4pl(integer, integer) RETURNS integer "
       "LANGUAGE internal STRICT IMMUTABLE AS 'int4pl'"},
      {"perm-plpython3u",
       "CREATE FUNCTION py_one() RETURNS integer LANGUAGE plpython3u AS $$ return 1 $$"},
      {"perm-procedure-c",
       "CREATE OR REPLACE PROCEDURE ext.sync_job(integer DEFAULT 0) "
       "LANGUAGE c AS '$libdir/ext', $fn$sync_job$fn$"},
  };
  for (const auto &[name, sql] : permutations) {
    const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, sql);
    expect(rc.ok(), name, "compileRoutine failed:" + diagText(rc.diagnostics));
    const auto c = sc::compile(sc::Dialect::PostgreSQL, sql);
    expect(c && c->diagnostics.empty(), name, "compile failed:" + (c ? diagText(c->diagnostics) : "null"));
  }

  // 3. PostgreSQL-family profiles
  const std::vector<std::pair<std::string_view, sc::SqlExtension>> pgFamily = {
      {"pg-none", sc::SqlExtension::None},
      {"pg-opengauss", sc::SqlExtension::OpenGauss},
      {"pg-highgo", sc::SqlExtension::HighGo},
      {"pg-ivorysql", sc::SqlExtension::IvorySql},
      {"pg-vastbase", sc::SqlExtension::Vastbase},
      {"pg-polardb", sc::SqlExtension::PolarDbPostgres},
      {"pg-greenplum", sc::SqlExtension::Greenplum},
      {"pg-yugabyte", sc::SqlExtension::YugabyteDb},
      {"pg-edb", sc::SqlExtension::EdbAdvancedServer},
      {"pg-timescale", sc::SqlExtension::TimescaleDb},
      {"pg-alloydb", sc::SqlExtension::AlloyDb},
  };
  for (const auto &[label, ext] : pgFamily) {
    sc::LanguageOptions opts;
    opts.extension = ext;
    const auto rc = sc::compileRoutine(sc::Dialect::PostgreSQL, kSysdateSql, opts);
    expect(rc.ok(), label, "compileRoutine failed:" + diagText(rc.diagnostics));
    const auto c = sc::compile(sc::Dialect::PostgreSQL, kSysdateSql, opts);
    expect(c && c->diagnostics.empty(), label, "compile failed:" + (c ? diagText(c->diagnostics) : "null"));
  }

  // 4. Negative validation
  expectRoutineError("neg-internal-two-arg",
                     "CREATE FUNCTION f() RETURNS integer LANGUAGE internal AS 'a', 'b'",
                     sc::DiagnosticCode::InvalidQueryShape);
  expectRoutineError("neg-sql-two-arg",
                     "CREATE FUNCTION f() RETURNS integer LANGUAGE sql AS $$ SELECT 1 $$, 'b'",
                     sc::DiagnosticCode::InvalidQueryShape);
  expectRoutineError("neg-nonstring-sym",
                     "CREATE FUNCTION f() RETURNS integer AS '$libdir/orafce', 123 LANGUAGE c",
                     sc::DiagnosticCode::ExpectedToken);
  expectRoutineError("neg-dup-language",
                     "CREATE FUNCTION f() RETURNS integer LANGUAGE c AS '$libdir/x' LANGUAGE c",
                     sc::DiagnosticCode::ExpectedToken);
  expectRoutineError("neg-do-language-c",
                     "DO LANGUAGE c $$ x $$;",
                     sc::DiagnosticCode::UnsupportedSyntax);

  if (gFailures > 0) {
    std::cerr << gFailures << " postgres_external_routine_test failure(s)\n";
    return 1;
  }
  std::cout << "postgres_external_routine_test: all checks passed\n";
  return 0;
}
