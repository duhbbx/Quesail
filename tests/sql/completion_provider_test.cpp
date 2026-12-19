#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

using namespace quesail::sql::compiler;

namespace {

struct ScopedProvider {
  std::string id;
  explicit ScopedProvider(std::shared_ptr<const ICompletionProvider> provider)
      : id(provider->id()) {
    const bool ok = CompletionProviderRegistry::instance().registerProvider(std::move(provider));
    assert(ok);
  }
  ~ScopedProvider() {
    CompletionProviderRegistry::instance().unregisterProvider(id);
  }
};

struct ScopedPlugin {
  std::string id;
  explicit ScopedPlugin(DialectPlugin plugin) : id(plugin.id) {
    const bool ok = DialectRegistry::instance().registerPlugin(std::move(plugin));
    assert(ok);
  }
  ~ScopedPlugin() {
    DialectRegistry::instance().unregisterPlugin(id);
  }
};

ColumnDefinition makeCol(std::string name, ValueType type) {
  ColumnDefinition col;
  col.name = std::move(name);
  col.type = type;
  return col;
}

bool hasItem(const CompletionResult &result,
             std::string_view label,
             CompletionKind kind) {
  return std::any_of(result.items.begin(), result.items.end(), [&](const CompletionItem &item) {
    return item.label == label && item.kind == kind;
  });
}

bool hasItemLabel(const CompletionResult &result, std::string_view label) {
  return std::any_of(result.items.begin(), result.items.end(), [&](const CompletionItem &item) {
    return item.label == label;
  });
}

bool hasTrace(const CompletionResult &result, std::string_view providerId) {
  return std::any_of(result.providerTrace.begin(), result.providerTrace.end(),
                     [&](const CompletionProviderTrace &entry) {
                       return entry.providerId == providerId;
                     });
}

class CustomFallbackProvider final : public ICompletionProvider {
public:
  mutable bool sawSpec = false;
  mutable bool sawPrefix = false;
  mutable bool sawRelation = false;
  mutable CstClauseKind observedClause = CstClauseKind::Unknown;

  std::string_view id() const override { return "test_custom_fallback"; }
  CompletionStage stage() const override { return CompletionStage::Fallback; }
  int priority() const override { return 50; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    sawSpec = ctx.spec != nullptr;
    sawPrefix = ctx.prefix == "QUARK";
    sawRelation = ctx.visibleRelations && !ctx.visibleRelations->empty();
    observedClause = ctx.clause;
    sink.emit("QUARK_CUSTOM_FN", "QUARK_CUSTOM_FN()", "custom stateless provider",
              CompletionKind::Function, 240, 16);
  }
};

class ClaimingPreDispatchProvider final : public ICompletionProvider {
public:
  std::string_view id() const override { return "test_claiming_predispatch"; }
  CompletionStage stage() const override { return CompletionStage::PreDispatch; }
  int priority() const override { return 900; }

  void provide(const CompletionContext &ctx, CompletionSink &sink) const override {
    if (ctx.prefix != "MAGICCLAIM") return;
    sink.emit("MAGICCLAIM_ONLY", "MAGICCLAIM_ONLY", "claimed pre-dispatch",
              CompletionKind::Snippet, 500);
    sink.claim();
  }
};

void testBuiltInProvidersRegistered() {
  const auto ids = CompletionProviderRegistry::instance().registeredProviderIds();
  auto contains = [&](std::string_view target) {
    return std::find(ids.begin(), ids.end(), target) != ids.end();
  };
  assert(contains("dialect_plugin_pack"));
  assert(contains("cst_scope_symbols"));
  assert(contains("join_condition_hints"));
  assert(contains("like_wildcard_snippet"));
}

void testCustomStatelessProviderAndClaim() {
  auto fallback = std::make_shared<CustomFallbackProvider>();
  auto pre = std::make_shared<ClaimingPreDispatchProvider>();
  {
    ScopedProvider guardFallback(fallback);
    ScopedProvider guardPre(pre);

    MemoryCatalog catalog;
    TableDefinition users;
    users.name = "users";
    users.columns.push_back(makeCol("id", ValueType::Integer));
    catalog.tables.push_back(users);

    CompletionOptions opts;
    opts.enableTrace = true;
    const std::string sql = "SELECT QUARK FROM users";
    const auto result = completeSql(Dialect::PostgreSQL, sql, 12, &catalog, {}, opts);
    assert(hasItem(result, "QUARK_CUSTOM_FN", CompletionKind::Function));
    assert(hasTrace(result, "test_custom_fallback"));
    assert(fallback->sawSpec);
    assert(fallback->sawPrefix);
    assert(fallback->sawRelation);

    // PreDispatch claim should short-circuit downstream providers and emit only MAGICCLAIM_ONLY.
    const std::string claimSql = "SELECT MAGICCLAIM FROM users";
    const auto claimed = completeSql(Dialect::PostgreSQL, claimSql, 17, &catalog, {}, opts);
    assert(claimed.items.size() == 1);
    assert(hasItem(claimed, "MAGICCLAIM_ONLY", CompletionKind::Snippet));
    assert(hasTrace(claimed, "test_claiming_predispatch"));
    assert(!hasTrace(claimed, "test_custom_fallback"));
  }

  // Unregistration must remove providers cleanly.
  const std::string afterSql = "SELECT QUARK FROM users";
  CompletionOptions opts;
  opts.enableTrace = true;
  const auto after = completeSql(Dialect::PostgreSQL, afterSql, 12, nullptr, {}, opts);
  assert(!hasItemLabel(after, "QUARK_CUSTOM_FN"));
  assert(!hasTrace(after, "test_custom_fallback"));
}

void testDialectPluginCompletionPack() {
  DialectPlugin plugin;
  plugin.id = "test_quark_dialect_pack";
  plugin.profile = {Dialect::PostgreSQL, SqlExtension::None};
  plugin.spec = buildBuiltinDialectSpec(plugin.profile);
  plugin.completionPack.generalKeywords = {"QUARK_HINT"};
  plugin.completionPack.statementKeywords = {"ANALYZE CLUSTER"};
  plugin.completionPack.createObjectKeywords = {"STREAMING VIEW"};
  plugin.completionPack.dataTypes = {"GEO_POLYGON"};
  plugin.completionPack.entries.push_back(DialectCompletionEntry{
      "QUARK_SCORE", "QUARK_SCORE()", "plugin scalar function",
      DialectCompletionKind::Function, DialectCompletionSite::Expression, 220, 12});
  plugin.completionPack.entries.push_back(DialectCompletionEntry{
      "QUARK TEMPLATE", "SELECT QUARK_SCORE();", "plugin statement snippet",
      DialectCompletionKind::Snippet, DialectCompletionSite::Statement, 210});

  CompletionOptions opts;
  opts.enableTrace = true;
  opts.maxItems = 256;
  {
    ScopedPlugin guard(std::move(plugin));

    const auto stmtRes = completeSql(Dialect::PostgreSQL, "", 0, nullptr, {}, opts);
    assert(hasItem(stmtRes, "ANALYZE CLUSTER", CompletionKind::Keyword));
    assert(hasItem(stmtRes, "QUARK TEMPLATE", CompletionKind::Snippet));
    assert(hasTrace(stmtRes, "dialect_plugin_pack"));

    const auto createRes = completeSql(Dialect::PostgreSQL, "CREATE ", 7, nullptr, {}, opts);
    assert(hasItem(createRes, "STREAMING VIEW", CompletionKind::Keyword));

    const auto typeRes = completeSql(Dialect::PostgreSQL, "CREATE TABLE t (c GEO", 21, nullptr, {}, opts);
    assert(hasItem(typeRes, "GEO_POLYGON", CompletionKind::Type));

    const auto exprRes = completeSql(Dialect::PostgreSQL, "SELECT QUARK", 12, nullptr, {}, opts);
    assert(hasItem(exprRes, "QUARK_HINT", CompletionKind::Keyword));
    assert(hasItem(exprRes, "QUARK_SCORE", CompletionKind::Function));
  }

  // After unregistering plugin, synthetic entries must disappear.
  const auto cleanExpr = completeSql(Dialect::PostgreSQL, "SELECT QUARK", 12, nullptr, {}, opts);
  assert(!hasItemLabel(cleanExpr, "QUARK_HINT"));
  assert(!hasItemLabel(cleanExpr, "QUARK_SCORE"));
  const auto cleanType = completeSql(Dialect::PostgreSQL, "CREATE TABLE t (c GEO", 21, nullptr, {}, opts);
  assert(!hasItemLabel(cleanType, "GEO_POLYGON"));
}

void testBuiltInLikeWildcardAndJoinHints() {
  CompletionOptions opts;
  opts.enableTrace = true;

  // LIKE wildcard uses DialectSpec::preferredStringLiteralQuote.
  const std::string pgLike = "SELECT * FROM t WHERE name LIKE ";
  const auto pgRes = completeSql(Dialect::PostgreSQL, pgLike, pgLike.size(), nullptr, {}, opts);
  assert(hasItem(pgRes, "'%%'", CompletionKind::Snippet));
  assert(hasTrace(pgRes, "like_wildcard_snippet"));

  const std::string accessLike = "SELECT * FROM t WHERE name LIKE ";
  const auto accessRes = completeSql(Dialect::Access, accessLike, accessLike.size(), nullptr, {}, opts);
  assert(hasItem(accessRes, "\"%%\"", CompletionKind::Snippet));
  assert(hasTrace(accessRes, "like_wildcard_snippet"));

  // Join ON hints served by JoinConditionCompletionProvider.
  MemoryCatalog catalog;
  TableDefinition users;
  users.name = "users";
  users.columns.push_back(makeCol("id", ValueType::Integer));
  users.primaryKey = {"id"};
  users.primaryKeyKnown = true;
  TableDefinition orders;
  orders.name = "orders";
  orders.columns.push_back(makeCol("id", ValueType::Integer));
  orders.columns.push_back(makeCol("user_id", ValueType::Integer));
  ForeignKeyDefinition fk;
  fk.name = "fk_orders_user";
  fk.columns = {"user_id"};
  fk.refTable = "users";
  fk.refColumns = {"id"};
  orders.foreignKeys.push_back(fk);
  catalog.tables.push_back(users);
  catalog.tables.push_back(orders);

  const std::string joinSql = "SELECT * FROM users u JOIN orders o ON ";
  const auto joinRes = completeSql(Dialect::PostgreSQL, joinSql, joinSql.size(), &catalog, {}, opts);
  assert(hasItemLabel(joinRes, "o.user_id = u.id") || hasItemLabel(joinRes, "u.id = o.user_id"));
  assert(hasTrace(joinRes, "join_condition_hints"));

  // Built-in CST routine scope symbols served by CstScopeSymbolProvider.
  const std::string procSql =
      "CREATE PROCEDURE p(p_limit INT) LANGUAGE plpgsql AS $$ BEGIN SELECT p_ FROM orders; END; $$";
  const auto pos = procSql.find("p_ ") + 2;
  const auto procRes = completeSql(Dialect::PostgreSQL, procSql, pos, &catalog, {}, opts);
  assert(hasItemLabel(procRes, "p_limit"));
}

} // namespace

int main() {
  testBuiltInProvidersRegistered();
  testCustomStatelessProviderAndClaim();
  testDialectPluginCompletionPack();
  testBuiltInLikeWildcardAndJoinHints();
  std::cout << "completion_provider_test: ALL PASSED\n";
  return 0;
}
