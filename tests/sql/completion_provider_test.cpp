#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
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
  assert(contains("early_site_router"));
  assert(contains("dialect_column_wildcard"));
  assert(contains("object_ddl"));
  assert(contains("row_ordinality"));
  assert(contains("predicate_operator"));
  assert(contains("select_continuation"));
  assert(contains("additive_tail_probe"));
  assert(contains("cst_clause_router"));
  assert(contains("dialect_keyword_hints"));
  assert(contains("dialect_plugin_pack"));
  assert(contains("cst_scope_symbols"));
  assert(contains("join_condition_hints"));
  assert(contains("like_wildcard_snippet"));

  assert(CompletionProviderRegistry::stageName(CompletionStage::EarlySite) == "early_site");
  assert(CompletionProviderRegistry::stageName(CompletionStage::ClauseGrammar) == "clause_grammar");
  assert(CompletionProviderRegistry::stageName(CompletionStage::PredicateOperator) == "predicate_operator");
  assert(CompletionProviderRegistry::stageName(CompletionStage::TailContinuation) == "tail_continuation");
  assert(CompletionProviderRegistry::stageName(CompletionStage::CstClause) == "cst_clause");
  assert(CompletionProviderRegistry::stageName(CompletionStage::ScopeSymbol) == "scope_symbols");
  assert(CompletionProviderRegistry::stageName(CompletionStage::ScopeSymbols) == "scope_symbols");
  assert(CompletionProviderRegistry::stageName(CompletionStage::DialectKeyword) == "dialect_keyword");
  assert(CompletionProviderRegistry::stageName(CompletionStage::Fallback) == "fallback");
}

void testDialectCompletionTraitsAndTags() {
  assert(dialectMatches(Dialect::MySQL, DialectCompletionTag::AnyMySqlFamily));
  assert(dialectMatches(Dialect::MariaDB, DialectCompletionTag::AnyMySqlFamily));
  assert(dialectMatches(Dialect::TiDB, DialectCompletionTag::AnyMySqlFamily));
  assert(dialectMatches(Dialect::OceanBase, DialectCompletionTag::AnyMySqlFamily));
  assert(!dialectMatches(Dialect::PostgreSQL, DialectCompletionTag::AnyMySqlFamily));
  assert(dialectMatches(Dialect::PostgreSQL, DialectCompletionTag::PostgreSql));

  assert(completionDialectTraits(Dialect::PostgreSQL).supportsWindowExclude);
  assert(completionDialectTraits(Dialect::PostgreSQL).supportsWindowNullPlacement);
  assert(completionDialectTraits(Dialect::PostgreSQL).supportsOnTrueJoin);
  assert(completionDialectTraits(Dialect::Oracle).supportsDualTable);
  assert(completionDialectTraits(Dialect::Oracle).supportsOffsetRowsKeyword);
  assert(completionDialectTraits(Dialect::SQLServer).supportsOffsetRowsKeyword);
  assert(completionDialectTraits(Dialect::SQLServer).supportsApplyOperator);
  assert(!completionDialectTraits(Dialect::SQLite).supportsCallStatement);
  assert(!completionDialectTraits(Dialect::TiDB).supportsCallStatement);
  assert(!completionDialectTraits(Dialect::SQLServer).supportsCallStatement);
  assert(completionDialectTraits(Dialect::PostgreSQL).supportsCallStatement);

  const DialectProfile dameng{Dialect::Oracle, SqlExtension::Dameng};
  assert(completionDialectTraits(dameng).supportsHierarchyClauses);
  const DialectProfile doris{Dialect::MySQL, SqlExtension::Doris};
  assert(completionDialectTraits(doris).supportsSpecializedCastTypes);
  const DialectProfile ch{Dialect::MySQL, SqlExtension::ClickHouse};
  assert(completionDialectTraits(ch).supportsBacktickQuotes);
  assert(builtinDialectCompletionPack(DialectProfile{Dialect::PostgreSQL, SqlExtension::None})
             .traits.hasTag(DialectCompletionTag::PostgreSql));
}

void testMultiStageTraceAndNestedCteScope() {
  MemoryCatalog catalog;
  TableDefinition users;
  users.name = "users";
  users.columns.push_back(makeCol("id", ValueType::Integer));
  users.columns.push_back(makeCol("name", ValueType::String));
  catalog.tables.push_back(users);

  CompletionOptions opts;
  opts.enableTrace = true;

  // Predicate operator stage driven through CompletionProviderRegistry (no CompletionPipeline).
  const std::string predSql = "SELECT * FROM users WHERE name ";
  const auto predRes = completeSql(Dialect::PostgreSQL, predSql, predSql.size(), &catalog, {}, opts);
  assert(hasTrace(predRes, "predicate_operator"));
  assert(!predRes.providerTrace.empty());
  assert(predRes.providerTrace.back().providerId == "predicate_operator");
  assert(predRes.providerTrace.back().stage == "predicate_operator");
  assert(predRes.providerTrace.back().claimed);

  // Tail continuation stage driven through CompletionProviderRegistry.
  const std::string tailSql = "SELECT * FROM users ";
  const auto tailRes = completeSql(Dialect::PostgreSQL, tailSql, tailSql.size(), &catalog, {}, opts);
  assert(hasTrace(tailRes, "select_continuation"));
  assert(!tailRes.providerTrace.empty());
  assert(tailRes.providerTrace.back().providerId == "select_continuation");
  assert(tailRes.providerTrace.back().stage == "tail_continuation");
  assert(tailRes.providerTrace.back().claimed);

  // Nested CTE + subquery column completion via CST + ScopeResolver backbone.
  const std::string cteSql =
      "WITH base_cte AS (SELECT id, name FROM users), "
      "outer_cte AS (SELECT id, name FROM base_cte) "
      "SELECT o. FROM outer_cte o";
  const auto ctePos = cteSql.find("o. ") + 2;
  const auto cteRes = completeSql(Dialect::PostgreSQL, cteSql, ctePos, &catalog, {}, opts);
  assert(hasItemLabel(cteRes, "id"));
  assert(hasItemLabel(cteRes, "name"));

  // Procedural local variable and parameter completion via end-to-end completeSql
  // and direct ScopeSymbols provider dispatch (cst_scope_symbols).
  const std::string plSql =
      "CREATE FUNCTION f(p_factor INT) RETURNS INT LANGUAGE plpgsql AS $$ "
      "DECLARE v_total INT; BEGIN SELECT v_ FROM users; RETURN p_factor; END; $$";
  const auto vPos = plSql.find("v_ ") + 2;
  const auto vRes = completeSql(Dialect::PostgreSQL, plSql, vPos, &catalog, {}, opts);
  assert(hasItemLabel(vRes, "v_total"));

  struct CollectingSink final : CompletionSink {
    std::vector<std::string> labels;
    std::string formatIdentifier(const std::string &name, bool) const override { return name; }
    std::string foldIdentifier(std::string_view name) const override { return std::string(name); }
    void doEmit(std::string label, std::string, std::string, CompletionKind, int,
                std::size_t, std::size_t, std::optional<SourceRange>,
                std::string_view, std::string_view) override {
      labels.push_back(std::move(label));
    }
    void doEmitKeyword(const std::string &word, const char *, int) override { labels.push_back(word); }
  };
  const auto cstCtx = analyzeCompletionContext(Dialect::PostgreSQL, plSql, vPos, &catalog, {});
  CompletionContext stageCtx;
  stageCtx.dialect = Dialect::PostgreSQL;
  stageCtx.source = plSql;
  stageCtx.cursor = vPos;
  stageCtx.siteKind = CompletionSiteKind::Expression;
  stageCtx.cstContext = &cstCtx;
  stageCtx.catalog = &catalog;
  CollectingSink sink;
  std::vector<CompletionProviderTrace> trace;
  CompletionProviderRegistry::instance().runStage(CompletionStage::ScopeSymbols, stageCtx, sink, &trace);
  assert(std::find(sink.labels.begin(), sink.labels.end(), "v_total") != sink.labels.end());
  assert(std::any_of(trace.begin(), trace.end(), [](const CompletionProviderTrace &entry) {
    return entry.providerId == "cst_scope_symbols" && entry.stage == "scope_symbols";
  }));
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

void testIncompleteSqlCstRecoveryCompletion() {
  MemoryCatalog catalog;
  TableDefinition users;
  users.name = "users";
  users.columns.push_back(makeCol("id", ValueType::Integer));
  users.columns.push_back(makeCol("email", ValueType::String));
  TableDefinition orders;
  orders.name = "orders";
  orders.columns.push_back(makeCol("id", ValueType::Integer));
  orders.columns.push_back(makeCol("user_id", ValueType::Integer));
  catalog.tables.push_back(users);
  catalog.tables.push_back(orders);

  // 1. Qualifier completion inside query with unclosed trailing WHERE (
  {
    const std::string sql = "SELECT u. FROM users u WHERE (";
    const std::size_t pos = sql.find("u.") + 2;
    const auto res = completeSql(Dialect::PostgreSQL, sql, pos, &catalog, {});
    assert(hasItemLabel(res, "id"));
    assert(hasItemLabel(res, "email"));
  }
  // 2. CTE recovery with broken trailing clause
  {
    const std::string sql = "WITH active_users AS (SELECT id FROM users) SELECT  FROM active_users WHERE (";
    const std::size_t pos = sql.find("SELECT  ") + 7;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, pos, &catalog, {});
    assert(ctx.resolvedFromAstOrCst);
    assert(std::find(ctx.visibleCtes.begin(), ctx.visibleCtes.end(), "active_users") !=
           ctx.visibleCtes.end());
  }
  // 3. JOIN ON incomplete condition keeps both aliases and columns visible
  {
    const std::string sql = "SELECT id FROM users u JOIN orders o ON ";
    const auto res = completeSql(Dialect::PostgreSQL, sql, sql.size(), &catalog, {});
    assert(hasItemLabel(res, "u") || hasItemLabel(res, "o") || hasItemLabel(res, "u.id"));
  }
}

} // namespace

int main() {
  testBuiltInProvidersRegistered();
  testDialectCompletionTraitsAndTags();
  testCustomStatelessProviderAndClaim();
  testDialectPluginCompletionPack();
  testBuiltInLikeWildcardAndJoinHints();
  testMultiStageTraceAndNestedCteScope();
  testIncompleteSqlCstRecoveryCompletion();
  std::cout << "completion_provider_test: ALL PASSED\n";
  return 0;
}
