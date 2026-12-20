#include "quesail/sql/c_api.h"
#include "quesail/sql/compiler/dialect_manifest.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/optimizer/rewrite_rule_dsl.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

int failures = 0;

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++failures;
  }
}

std::string takeCapiString(char *ptr) {
  check(ptr != nullptr, "C ABI out_json pointer must be non-null");
  if (!ptr) return {};
  std::string out(ptr);
  quesail_sql_free(ptr);
  return out;
}

void testManifestParseAndRegisterLifecycle() {
  auto &reg = sc::DialectRegistry::instance();
  const sc::DialectProfile target{sc::Dialect::VoltDb, sc::SqlExtension::None};
  const std::string origFamily(sc::dialectSpecFor(target).engineFamily);
  const auto origQuote = sc::dialectSpecFor(target).quoteIdentifier("users");

  constexpr const char *kManifest = R"json({
    "id": "custom_analytics_v1",
    "displayName": "Custom Analytics SQL",
    "baseDialect": "voltdb",
    "extension": "analytics-ext",
    "quoteStyle": "backtick",
    "dollarQuoting": true,
    "nestedComments": true,
    "hashComments": false,
    "keywords": ["TIMESLICE", "RESAMPLE"],
    "builtinFunctions": [
      {
        "name": "HLL_ESTIMATE",
        "signature": "HLL_ESTIMATE(sketch)",
        "returnType": "BIGINT",
        "doc": "Returns approximate distinct count"
      }
    ],
    "typeAliases": {
      "MY_STR": "VARCHAR",
      "MY_BOOL": "BOOLEAN"
    },
    "scalarFunctionRewrites": {
      "MY_LEN": "CHAR_LENGTH",
      "MY_NVL": "COALESCE"
    },
    "capabilityOverrides": {
      "supportsCtes": true,
      "supportsWindowFunctions": true,
      "supportsReturning": true,
      "supportsGroupingSets": false,
      "supportsLateral": true
    }
  })json";

  sc::DialectManifest parsed;
  std::string err;
  check(sc::parseDialectManifestJson(kManifest, parsed, &err),
        "parseDialectManifestJson must succeed: " + err);
  check(parsed.id == "custom_analytics_v1", "manifest id mismatch");
  check(parsed.displayName == "Custom Analytics SQL", "manifest displayName mismatch");
  check(parsed.quoteStyle == sc::IdentifierQuoteStyle::Backtick, "manifest quoteStyle mismatch");
  check(parsed.dollarQuoting && parsed.nestedComments && !parsed.hashComments,
        "manifest lexical flags mismatch");
  check(parsed.keywords.size() == 2, "manifest keywords count mismatch");
  check(parsed.builtinFunctions.size() == 1, "manifest builtinFunctions count mismatch");
  check(parsed.capabilityOverrides.supportsReturning.value_or(false),
        "capabilityOverrides.supportsReturning must be true");
  check(!parsed.capabilityOverrides.supportsGroupingSets.value_or(true),
        "capabilityOverrides.supportsGroupingSets must be false");

  std::string registeredId;
  check(sc::registerDialectManifestJson(kManifest, &registeredId, &err),
        "registerDialectManifestJson must succeed: " + err);
  check(registeredId == "custom_analytics_v1", "registeredId mismatch");

  const auto plugin = reg.findPluginById("CUSTOM_ANALYTICS_V1");
  check(plugin.has_value(), "findPluginById must find registered manifest case-insensitively");
  check(sc::dialectSpecFor(target).supportsReturning, "supportsReturning override must apply");
  check(!sc::dialectSpecFor(target).supportsGroupingSets, "supportsGroupingSets override must apply");
  check(sc::dialectSpecFor(target).supportsLateral, "supportsLateral override must apply");

  const auto mappedExact = reg.mapCastTypeHook(target, "my_bool");
  check(mappedExact && *mappedExact == "BOOLEAN", "mapCastTypeHook exact match failed");
  const auto mappedWithArgs = reg.mapCastTypeHook(target, "MY_STR(128)");
  check(mappedWithArgs && *mappedWithArgs == "VARCHAR(128)",
        "mapCastTypeHook modifier preservation failed");
  check(!reg.mapCastTypeHook(target, "UNMAPPED_TYPE").has_value(),
        "unmapped type must return nullopt");

  const auto mappedFn = reg.mapScalarFunctionHook(target, "my_nvl");
  check(mappedFn && *mappedFn == "COALESCE", "mapScalarFunctionHook failed");

  const auto quoted = reg.quoteIdentifierHook(target, "a`b");
  check(quoted && *quoted == "`a``b`", "quoteIdentifierHook backtick escaping failed");

  if (plugin) {
    bool foundKw = false;
    bool foundFn = false;
    for (const auto &kw : plugin->completionPack.generalKeywords) {
      if (kw == "TIMESLICE") foundKw = true;
    }
    for (const auto &e : plugin->completionPack.entries) {
      if (e.label == "HLL_ESTIMATE" && e.kind == sc::DialectCompletionKind::Function &&
          e.detail.find("BIGINT") != std::string::npos) {
        foundFn = true;
      }
    }
    check(foundKw, "completionPack must contain manifest keyword TIMESLICE");
    check(foundFn, "completionPack must contain manifest function HLL_ESTIMATE");
  }

  check(reg.unregisterPlugin("custom_analytics_v1"), "unregisterPlugin must succeed");
  check(!reg.findPluginById("custom_analytics_v1").has_value(),
        "plugin must be removed after unregister");
  check(sc::dialectSpecFor(target).engineFamily == origFamily,
        "engineFamily must restore after unregister");
  check(sc::dialectSpecFor(target).quoteIdentifier("users") == origQuote,
        "quoteIdentifier must restore after unregister");
}

void testManifestArrayPairSyntaxAndBracketQuoting() {
  constexpr const char *kManifest = R"json({
    "id": "pair_syntax_test",
    "baseDialect": "sqlite",
    "quoteStyle": "bracket",
    "typeAliases": [
      {"source": "TXT", "target": "TEXT"}
    ],
    "scalarFunctionRewrites": [
      {"from": "OLD_FN", "to": "NEW_FN"}
    ]
  })json";

  sc::DialectManifest m;
  std::string err;
  check(sc::parseDialectManifestJson(kManifest, m, &err),
        "array-of-pairs manifest syntax must parse: " + err);
  check(m.displayName == "pair_syntax_test", "missing displayName must default to id");
  check(m.typeAliases.size() == 1 && m.typeAliases[0].first == "TXT" &&
            m.typeAliases[0].second == "TEXT",
        "typeAliases array entry mismatch");
  check(m.scalarFunctionRewrites.size() == 1 && m.scalarFunctionRewrites[0].first == "OLD_FN",
        "scalarFunctionRewrites array entry mismatch");

  const sc::DialectPlugin plugin = sc::dialectManifestToPlugin(m);
  check(plugin.quoteIdentifier && plugin.quoteIdentifier("col]1") == "[col]]1]",
        "bracket quoting must escape ']'");
}

void testManifestErrors() {
  sc::DialectManifest out;
  std::string err;

  check(!sc::parseDialectManifestJson("", out, &err), "empty JSON must fail");
  check(!sc::parseDialectManifestJson("[]", out, &err), "non-object root must fail");
  check(!sc::parseDialectManifestJson(R"({"baseDialect":"postgresql"})", out, &err),
        "missing id must fail");
  check(!sc::parseDialectManifestJson(R"({"id":"x"})", out, &err),
        "missing baseDialect must fail");
  check(!sc::parseDialectManifestJson(R"({"id":"x","baseDialect":"no_such_db"})", out, &err),
        "unknown baseDialect must fail");
  check(!sc::parseDialectManifestJson(R"({"id":"x","baseDialect":"postgresql","quoteStyle":"tilde"})", out, &err),
        "unknown quoteStyle must fail");
  check(!sc::parseDialectManifestJson(R"({"id":"x","baseDialect":"postgresql",})", out, &err),
        "trailing comma must fail strict JSON parser");
  check(!sc::parseDialectManifestJson(R"({"id":"x\q","baseDialect":"postgresql"})", out, &err),
        "invalid escape sequence must fail strict JSON parser");
  check(!sc::parseDialectManifestJson(R"({"id":"x","baseDialect":"postgresql","keywords":"SELECT"})", out, &err),
        "wrong type for keywords must fail");

  // Oversized (> 256 KB)
  const std::string_view oversizedPrefix = R"({"id":"x","baseDialect":"sqlite"})";
  std::string oversized(sc::kDialectManifestMaxBytes + 64, ' ');
  oversized.replace(0, oversizedPrefix.size(), oversizedPrefix);
  check(!sc::parseDialectManifestJson(oversized, out, &err), "oversized manifest must fail");

  // Excessive nesting (> 32)
  std::string deep = R"({"id":"x","baseDialect":"sqlite","extra":)";
  for (int i = 0; i < 40; ++i) deep.push_back('[');
  for (int i = 0; i < 40; ++i) deep.push_back(']');
  deep.push_back('}');
  check(!sc::parseDialectManifestJson(deep, out, &err), "deeply nested manifest must fail");
}

void testRewriteRulePackFeatures() {
  constexpr const char *kPackJson = R"json({
    "name": "oracle-to-pg-demo",
    "version": "1.0.0",
    "rules": [
      {
        "id": "fn.nvl_to_coalesce",
        "title": "Rewrite NVL to COALESCE",
        "sourceDialects": ["oracle"],
        "targetDialects": ["pg"],
        "priority": 100,
        "enabled": true,
        "matchKind": "function_call",
        "pattern": "NVL",
        "replacement": "COALESCE($1, $2)",
        "note": "Standard ANSI null fallback"
      },
      {
        "id": "fn.nvl_low_prio",
        "title": "Lower priority NVL rule",
        "sourceDialects": ["oracle"],
        "targetDialects": ["postgresql"],
        "priority": 10,
        "matchKind": "function_call",
        "pattern": "NVL",
        "replacement": "IFNULL(${args})"
      },
      {
        "id": "kw.sysdate",
        "title": "Rewrite SYSDATE to CURRENT_TIMESTAMP",
        "sourceDialects": ["oracle"],
        "targetDialects": ["postgresql"],
        "priority": 80,
        "matchKind": "keyword_sequence",
        "pattern": "SYSDATE",
        "replacement": "CURRENT_TIMESTAMP"
      },
      {
        "id": "kw.disabled_rule",
        "title": "Must not run",
        "enabled": false,
        "matchKind": "keyword_sequence",
        "pattern": "users",
        "replacement": "SHOULD_NOT_HAPPEN"
      },
      {
        "id": "kw.mysql_only",
        "title": "Must not run for Oracle",
        "sourceDialects": ["mysql"],
        "matchKind": "keyword_sequence",
        "pattern": "users",
        "replacement": "MYSQL_ONLY"
      },
      {
        "id": "rx.hint_tag",
        "title": "Rewrite legacy tag comment",
        "priority": 50,
        "matchKind": "regex",
        "pattern": "LEGACY_([0-9]+)",
        "replacement": "V$1$$"
      }
    ]
  })json";

  opt::RewriteRulePack pack;
  std::string err;
  check(opt::parseRewriteRulePackJson(kPackJson, pack, &err),
        "parseRewriteRulePackJson must succeed: " + err);
  check(pack.rules.size() == 6, "pack rule count mismatch");

  const std::string sql =
      "SELECT NVL(name, 'a, b)c'), NVL(NVL(x, y), z), SYSDATE, 'NVL(k, v) SYSDATE' "
      "FROM users /* SYSDATE NVL(p, q) */ -- LEGACY_42";

  const auto preview = opt::previewRewriteRulePack(
      sc::Dialect::Oracle, sc::Dialect::PostgreSQL, sql, pack);
  const auto applied = opt::applyRewriteRulePack(
      sc::Dialect::Oracle, sc::Dialect::PostgreSQL, sql, pack);

  check(preview.ok && applied.ok, "rewrite pack execution must succeed");
  check(preview.rewrittenSql == applied.rewrittenSql,
        "preview and apply must produce identical SQL");

  // High-priority rule wins; string literal and comment tokens untouched for FunctionCall/KeywordSequence.
  check(applied.rewrittenSql.find("COALESCE(name, 'a, b)c')") != std::string::npos,
        "NVL with comma/paren inside string literal must rewrite cleanly: " + applied.rewrittenSql);
  check(applied.rewrittenSql.find("COALESCE(NVL(x, y), z)") != std::string::npos,
        "nested NVL outer edit must win conflict resolution: " + applied.rewrittenSql);
  check(applied.rewrittenSql.find("CURRENT_TIMESTAMP") != std::string::npos,
        "SYSDATE keyword rewrite must apply: " + applied.rewrittenSql);
  check(applied.rewrittenSql.find("'NVL(k, v) SYSDATE'") != std::string::npos,
        "string literal must not be rewritten by FunctionCall/KeywordSequence rules");
  check(applied.rewrittenSql.find("/* SYSDATE NVL(p, q) */") != std::string::npos,
        "block comment must not be rewritten by FunctionCall/KeywordSequence rules");
  check(applied.rewrittenSql.find("FROM users") != std::string::npos,
        "disabled and non-matching dialect rules must not apply");
  check(applied.rewrittenSql.find("V42$") != std::string::npos,
        "regex capture rewrite with $$ escape must apply: " + applied.rewrittenSql);
  check(!applied.skippedConflicts.empty(),
        "overlapping low-priority and nested rules must populate skippedConflicts");
  check(applied.appliedEdits.size() == 4,
        "expected exactly 4 non-overlapping applied edits, got " +
            std::to_string(applied.appliedEdits.size()));
}

void testRewriteRulePackCstNodeAndErrors() {
  constexpr const char *kCstPack = R"json({
    "rules": [
      {
        "id": "cst.limit_to_fetch",
        "title": "Wrap LimitClause",
        "sourceDialects": ["postgresql"],
        "targetDialects": ["oracle"],
        "matchKind": "cst_node",
        "pattern": "LimitClause",
        "replacement": "FETCH FIRST 10 ROWS ONLY"
      },
      {
        "id": "fn.args_all",
        "title": "Forward all args with ${args}",
        "sourceDialects": ["postgresql"],
        "targetDialects": ["oracle"],
        "matchKind": "function_call",
        "pattern": "COALESCE",
        "replacement": "CUSTOM_COALESCE(${args})"
      }
    ]
  })json";

  opt::RewriteRulePack pack;
  std::string err;
  check(opt::parseRewriteRulePackJson(kCstPack, pack, &err),
        "CST rewrite pack must parse: " + err);
  const auto res = opt::applyRewriteRulePack(
      sc::Dialect::PostgreSQL, sc::Dialect::Oracle,
      "SELECT COALESCE(a, b, c) FROM t LIMIT 10", pack);
  check(res.ok, "CST rewrite execution must succeed");
  check(res.rewrittenSql.find("CUSTOM_COALESCE(a, b, c)") != std::string::npos,
        "${args} expansion failed: " + res.rewrittenSql);
  check(res.rewrittenSql.find("FETCH FIRST 10 ROWS ONLY") != std::string::npos,
        "CstNode LimitClause rewrite failed: " + res.rewrittenSql);

  // Error cases
  opt::RewriteRulePack bad;
  check(!opt::parseRewriteRulePackJson(R"({"name":"missing_rules"})", bad, &err),
        "missing rules array must fail");
  check(!opt::parseRewriteRulePackJson(
            R"({"rules":[{"id":"r1","matchKind":"bogus","pattern":"x"}]})", bad, &err),
        "unknown matchKind must fail");
  check(!opt::parseRewriteRulePackJson(
            R"({"rules":[{"id":"r1","matchKind":"regex","pattern":"[unclosed"}]})", bad, &err),
        "invalid regex must fail eagerly");
  check(!opt::parseRewriteRulePackJson(
            R"({"rules":[{"id":"r1","matchKind":"keyword","pattern":""}]})", bad, &err),
        "empty pattern must fail");
}

void testCAbiRoundTrip() {
  // 1. Valid manifest registration via C ABI
  char *outJson = nullptr;
  const char *manifestJson = R"json({
    "id": "capi_manifest_demo",
    "displayName": "CABI Demo SQL",
    "baseDialect": "voltdb",
    "quoteStyle": "double",
    "scalarFunctionRewrites": {"DEMO_FN": "UPPER"}
  })json";
  const int regRc = quesail_sql_register_dialect_manifest(manifestJson, &outJson);
  const std::string regResp = takeCapiString(outJson);
  check(regRc == 0, "quesail_sql_register_dialect_manifest must return 0");
  check(regResp.find("\"ok\":true") != std::string::npos,
        "C ABI manifest resp must contain ok:true: " + regResp);
  check(regResp.find("capi_manifest_demo") != std::string::npos,
        "C ABI manifest resp must contain id: " + regResp);
  check(sc::DialectRegistry::instance().findPluginById("capi_manifest_demo").has_value(),
        "C ABI registered plugin must be visible in DialectRegistry");
  check(sc::DialectRegistry::instance().unregisterPlugin("capi_manifest_demo"),
        "cleanup unregister of capi_manifest_demo failed");

  // 2. Invalid / NULL manifest via C ABI
  outJson = nullptr;
  check(quesail_sql_register_dialect_manifest(nullptr, &outJson) != 0,
        "null manifest_json must return non-zero");
  const std::string nullManifestResp = takeCapiString(outJson);
  check(nullManifestResp.find("\"ok\":false") != std::string::npos,
        "null manifest error JSON must contain ok:false");

  outJson = nullptr;
  check(quesail_sql_register_dialect_manifest("{bad json", &outJson) != 0,
        "bad manifest JSON must return non-zero");
  const std::string badManifestResp = takeCapiString(outJson);
  check(badManifestResp.find("\"ok\":false") != std::string::npos,
        "bad manifest error JSON must contain ok:false");

  // 3. Valid rewrite rule pack round-trip via C ABI
  const char *rulePackJson = R"json({
    "rules": [
      {
        "id": "capi.nvl",
        "title": "NVL to COALESCE",
        "sourceDialects": ["oracle"],
        "targetDialects": ["postgresql"],
        "priority": 10,
        "matchKind": "function_call",
        "pattern": "NVL",
        "replacement": "COALESCE($1, $2)"
      }
    ]
  })json";
  outJson = nullptr;
  const int rwRc = quesail_sql_apply_rewrite_pack(
      "oracle", "postgresql", "SELECT NVL(a, 0) FROM dual", rulePackJson, &outJson);
  const std::string rwResp = takeCapiString(outJson);
  check(rwRc == 0, "quesail_sql_apply_rewrite_pack must return 0");
  check(rwResp.find("\"ok\":true") != std::string::npos,
        "C ABI rewrite resp must contain ok:true: " + rwResp);
  check(rwResp.find("COALESCE(a, 0)") != std::string::npos,
        "C ABI rewrite resp must contain rewritten SQL: " + rwResp);
  check(rwResp.find("capi.nvl") != std::string::npos,
        "C ABI rewrite resp must contain applied ruleId: " + rwResp);

  // 4. Error & null out_json handling for rewrite pack C ABI
  outJson = nullptr;
  check(quesail_sql_apply_rewrite_pack("invalid_db", "postgresql", "SELECT 1", rulePackJson, &outJson) != 0,
        "unknown source_dialect must return non-zero");
  check(takeCapiString(outJson).find("\"ok\":false") != std::string::npos,
        "unknown source_dialect must return ok:false JSON");

  check(quesail_sql_apply_rewrite_pack("oracle", "postgresql", "SELECT 1", rulePackJson, nullptr) == 0,
        "null out_json must be handled safely on success");
  check(quesail_sql_apply_rewrite_pack(nullptr, "postgresql", "SELECT 1", rulePackJson, nullptr) != 0,
        "null args with null out_json must return non-zero safely");
}

} // namespace

int main() {
  testManifestParseAndRegisterLifecycle();
  testManifestArrayPairSyntaxAndBracketQuoting();
  testManifestErrors();
  testRewriteRulePackFeatures();
  testRewriteRulePackCstNodeAndErrors();
  testCAbiRoundTrip();
  if (failures > 0) {
    std::cerr << failures << " dialect manifest / rewrite DSL test failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "dialect_manifest_and_rewrite_dsl_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
