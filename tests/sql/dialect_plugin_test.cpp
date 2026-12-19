#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

struct DemoPayload {
  std::string tag;
};

namespace quesail::sql::compiler {
QUESAIL_DECLARE_DIALECT_EXT(DemoPayload, "test.custom.dialect53.ext", Dialect::VoltDb);
}

namespace {

int failures = 0;

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++failures;
  }
}

void testAllBuiltinDialectsParity() {
  const auto total = static_cast<int>(sc::Dialect::Count);
  check(total >= 50, "expected >= 50 built-in dialects");
  for (int i = 0; i < total; ++i) {
    const auto d = static_cast<sc::Dialect>(i);
    const sc::DialectProfile p{d, sc::SqlExtension::None};
    const auto &spec = sc::dialectSpecFor(p);
    const auto desc = sc::dialectDescriptor(p);
    const auto traits = sc::dialectSyntaxTraits(p);
    check(spec.profile == p, "spec profile mismatch for dialect " + std::to_string(i));
    check(!spec.canonicalName.empty(), "empty canonicalName for dialect " + std::to_string(i));
    check(desc.canonicalName == spec.canonicalName, "descriptor canonicalName drift");
    check(desc.family == spec.family, "descriptor family drift");
    check(desc.quoteStyle == spec.quoteStyle, "descriptor quoteStyle drift");
    check(desc.supportsQualify == spec.supportsQualify, "descriptor supportsQualify drift");
    check(desc.supportsReturning == spec.supportsReturning, "descriptor supportsReturning drift");
    check(desc.supportsOnConflict == spec.supportsOnConflict, "descriptor supportsOnConflict drift");
    check(desc.supportsOnDuplicateKey == spec.supportsOnDuplicateKey, "descriptor supportsOnDuplicateKey drift");
    check(traits.supportsIlike == spec.supportsIlike, "traits supportsIlike drift");
    check(traits.supportsRegexp == spec.supportsRegexp, "traits supportsRegexp drift");
    check(traits.supportsRlike == spec.supportsRlike, "traits supportsRlike drift");
    check(traits.supportsSimilarTo == spec.supportsSimilarTo, "traits supportsSimilarTo drift");
    check(traits.supportsHierarchyClauses == spec.supportsHierarchyClauses, "traits supportsHierarchyClauses drift");
    check(traits.supportsPrewhere == spec.supportsPrewhere, "traits supportsPrewhere drift");
    check(traits.supportsSqlJsonValueQuery == spec.supportsSqlJsonValueQuery, "traits supportsSqlJsonValueQuery drift");
  }
}

void testExtensionParity() {
  const auto &duck = sc::dialectSpecFor({sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb});
  check(!duck.supportsPlanSql && duck.supportsQualify && duck.engineFamily == "duckdb",
        "DuckDB spec parity mismatch");
  const auto &ch = sc::dialectSpecFor({sc::Dialect::MySQL, sc::SqlExtension::ClickHouse});
  check(ch.supportsPlanSql && ch.supportsPrewhere && ch.engineFamily == "clickhouse",
        "ClickHouse spec parity mismatch");
  const auto &dm = sc::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
  check(dm.supportsPlanSql && dm.emptyStringIsNull && dm.supportsNullableEmptyString &&
            dm.supportsHierarchyClauses && dm.engineFamily == "dameng",
        "Dameng spec parity mismatch");
  check(sc::isPredicateClauseHead({sc::Dialect::MySQL, sc::SqlExtension::ClickHouse}, "PREWHERE"),
        "ClickHouse PREWHERE must be predicate clause head");
  check(!sc::isPredicateClauseHead({sc::Dialect::MySQL, sc::SqlExtension::None}, "PREWHERE"),
        "MySQL PREWHERE must not be predicate clause head");
}

void testDynamicDialectPluginLifecycle() {
  auto &reg = sc::DialectRegistry::instance();
  const auto initialEpoch = reg.pluginEpoch();
  const sc::DialectProfile target{sc::Dialect::VoltDb, sc::SqlExtension::None};
  const std::string origFamily(sc::dialectSpecFor(target).engineFamily);
  const auto origQuote = sc::dialectSpecFor(target).quoteIdentifier("users");

  sc::DialectPlugin plugin;
  plugin.id = "test.custom.dialect53";
  plugin.profile = target;
  plugin.spec = sc::buildBuiltinDialectSpec(target);
  plugin.spec.engineFamily = "custom53";
  plugin.spec.quoteStyle = sc::IdentifierQuoteStyle::Backtick;
  plugin.spec.supportsPlanSql = true;
  plugin.spec.supportsPrewhere = true;
  plugin.spec.pagination = sc::PlanPaginationStyle::OffsetFetch;
  plugin.quoteIdentifier = [](std::string_view ident) -> std::optional<std::string> {
    return "<<" + std::string(ident) + ">>";
  };
  plugin.mapCastType = [](std::string_view raw) -> std::optional<std::string> {
    if (raw == "MY_INT") return "BIGINT53";
    return std::nullopt;
  };
  plugin.mapScalarFunction = [](std::string_view raw) -> std::optional<std::string> {
    if (raw == "MY_LEN") return "LEN53";
    return std::nullopt;
  };
  plugin.isClauseBoundary = [](std::string_view upperWord) -> std::optional<bool> {
    if (upperWord == "FILTER53") return true;
    return std::nullopt;
  };
  plugin.extPayloadKey = "test.custom.dialect53.ext";
  plugin.extDumper = [](const sc::DialectExtSlot &slot, std::ostream &out) {
    if (const auto *p = slot.as<DemoPayload>()) out << "{\"tag\":\"" << p->tag << "\"}";
  };
  plugin.extPrinter = [](const sc::DialectExtSlot &slot, std::ostream &out) {
    if (const auto *p = slot.as<DemoPayload>()) out << "TAG=" << p->tag;
  };

  check(reg.registerPlugin(plugin), "registerPlugin must succeed");
  check(reg.pluginEpoch() > initialEpoch, "pluginEpoch must increment");
  check(reg.findPluginById("TEST.CUSTOM.DIALECT53").has_value(), "case-insensitive plugin lookup");

  const auto &active = sc::dialectSpecFor(target);
  check(active.engineFamily == "custom53", "registered plugin engineFamily must apply");
  check(active.quoteIdentifier("users") == "<<users>>", "quoteIdentifier hook must apply");
  check(active.mapCastType("MY_INT") == "BIGINT53", "mapCastType hook must apply");
  check(active.mapScalarFunction("MY_LEN") == "LEN53", "mapScalarFunction hook must apply");
  check(sc::isPredicateClauseHead(target, "FILTER53"), "custom clause boundary hook must apply");

  const auto pol = opt::optimizerDialectPolicy(target);
  check(pol.engineFamily == "custom53" && pol.supportsPlanSql &&
            pol.pagination == sc::PlanPaginationStyle::OffsetFetch,
        "optimizerDialectPolicy must reflect registered plugin");

  const auto slot = sc::DialectExtSlot::make<DemoPayload>(DemoPayload{"v53"});
  std::ostringstream dumped, printed;
  check(reg.dumpRegisteredExtSlot(slot, dumped) && dumped.str() == "{\"tag\":\"v53\"}",
        "plugin extDumper must work");
  check(reg.printRegisteredExtSlot(slot, printed) && printed.str() == "TAG=v53",
        "plugin extPrinter must work");

  check(reg.unregisterPlugin("test.custom.dialect53"), "unregisterPlugin must succeed");
  check(!reg.findPluginById("test.custom.dialect53").has_value(), "plugin must be removed");
  check(sc::dialectSpecFor(target).engineFamily == origFamily, "engineFamily must restore after unregister");
  check(sc::dialectSpecFor(target).quoteIdentifier("users") == origQuote, "quoteIdentifier must restore");
  check(!sc::isPredicateClauseHead(target, "FILTER53"), "custom clause boundary must be cleared");
}

} // namespace

int main() {
  testAllBuiltinDialectsParity();
  testExtensionParity();
  testDynamicDialectPluginLifecycle();
  if (failures > 0) {
    std::cerr << failures << " dialect plugin test failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "dialect_plugin_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
