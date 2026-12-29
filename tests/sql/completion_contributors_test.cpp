// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_contributors.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace quesail::sql::compiler;

namespace {

struct ScopedGlobalContributor {
  std::string id;
  explicit ScopedGlobalContributor(std::shared_ptr<ICompletionContributor> contributor)
      : id(contributor ? std::string(contributor->id()) : std::string()) {
    const bool ok = globalCompletionContributorRegistry().registerContributor(std::move(contributor));
    assert(ok);
  }
  ~ScopedGlobalContributor() {
    if (!id.empty()) {
      globalCompletionContributorRegistry().unregisterContributor(id);
    }
  }
};

class RecordingContributor final : public ICompletionContributor {
public:
  RecordingContributor(std::string id,
                       CompletionStage stage,
                       int priority,
                       std::vector<CompletionItem> items,
                       std::vector<std::string> *log = nullptr,
                       std::string requiredTag = {})
      : id_(std::move(id)),
        stage_(stage),
        priority_(priority),
        items_(std::move(items)),
        log_(log),
        requiredTag_(std::move(requiredTag)) {}

  std::string_view id() const override { return id_; }
  CompletionStage stage() const override { return stage_; }
  int priority() const override { return priority_; }

  bool supports(const CompletionContributorContext &ctx) const override {
    return requiredTag_.empty() || ctx.hasTag(requiredTag_);
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    (void)ctx;
    if (log_) log_->push_back(id_);
    for (const auto &item : items_) out.push_back(item);
  }

private:
  std::string id_;
  CompletionStage stage_;
  int priority_;
  std::vector<CompletionItem> items_;
  std::vector<std::string> *log_;
  std::string requiredTag_;
};

CompletionItem makeItem(std::string label,
                        CompletionKind kind,
                        int priority,
                        std::string detail = {}) {
  CompletionItem item;
  item.label = std::move(label);
  item.insertText = item.label;
  item.kind = kind;
  item.priority = priority;
  item.detail = std::move(detail);
  item.cursor = item.insertText.size();
  return item;
}

bool containsItem(const std::vector<CompletionItem> &items,
                  std::string_view label,
                  CompletionKind kind) {
  return std::any_of(items.begin(), items.end(), [&](const CompletionItem &item) {
    return item.label == label && item.kind == kind;
  });
}

void testRegistrationAndOrdering() {
  CompletionContributorRegistry registry;
  assert(registry.count() == 0);
  assert(!registry.registerContributor(nullptr));
  assert(!registry.registerContributor(std::make_shared<RecordingContributor>(
      "", CompletionStage::Fallback, 10, std::vector<CompletionItem>{})));

  std::vector<std::string> runOrder;
  assert(registry.registerContributor(std::make_shared<RecordingContributor>(
      "fallback_low", CompletionStage::Fallback, 10,
      std::vector<CompletionItem>{makeItem("FALLBACK_LOW", CompletionKind::Keyword, 10)},
      &runOrder)));
  assert(registry.registerContributor(std::make_shared<RecordingContributor>(
      "fallback_high", CompletionStage::Fallback, 200,
      std::vector<CompletionItem>{makeItem("FALLBACK_HIGH", CompletionKind::Keyword, 200)},
      &runOrder)));
  assert(registry.registerContributor(std::make_shared<RecordingContributor>(
      "pack_mid", CompletionStage::DialectPack, 50,
      std::vector<CompletionItem>{makeItem("PACK_MID", CompletionKind::Function, 150)},
      &runOrder)));
  assert(registry.registerContributor(std::make_shared<RecordingContributor>(
      "pack_alpha", CompletionStage::DialectPack, 50,
      std::vector<CompletionItem>{makeItem("PACK_ALPHA", CompletionKind::Function, 150)},
      &runOrder)));

  assert(registry.count() == 4);
  const auto ordered = registry.orderedContributors();
  assert(ordered.size() == 4);
  assert(ordered[0]->id() == "pack_alpha");
  assert(ordered[1]->id() == "pack_mid");
  assert(ordered[2]->id() == "fallback_high");
  assert(ordered[3]->id() == "fallback_low");

  CompletionContributorContext ctx;
  ctx.profile = DialectProfile{Dialect::PostgreSQL};
  std::vector<CompletionItem> items;
  const std::size_t added = registry.runPipeline(ctx, items);
  assert(added == 4);
  assert(runOrder.size() == 4);
  assert(runOrder[0] == "pack_alpha");
  assert(runOrder[1] == "pack_mid");
  assert(runOrder[2] == "fallback_high");
  assert(runOrder[3] == "fallback_low");

  // Highest priority ranks first in merged output.
  assert(items.front().label == "FALLBACK_HIGH");
  assert(items.back().label == "FALLBACK_LOW");

  // Replacing an existing id updates metadata without duplicating entry.
  assert(registry.registerContributor(std::make_shared<RecordingContributor>(
      "fallback_low", CompletionStage::EarlySite, 300,
      std::vector<CompletionItem>{makeItem("REPLACED", CompletionKind::Keyword, 300)})));
  assert(registry.count() == 4);
  assert(registry.orderedContributors().front()->id() == "fallback_low");
}

void testDuplicateSuppressionAndUnregister() {
  CompletionContributorRegistry registry;
  registry.registerContributor(std::make_shared<RecordingContributor>(
      "winner", CompletionStage::Fallback, 200,
      std::vector<CompletionItem>{
          makeItem("CUSTOM_KW", CompletionKind::Keyword, 200, "winner_detail"),
          makeItem("CUSTOM_KW", CompletionKind::Function, 180, "fn_kind")}));
  registry.registerContributor(std::make_shared<RecordingContributor>(
      "loser", CompletionStage::Fallback, 50,
      std::vector<CompletionItem>{
          makeItem("custom_kw", CompletionKind::Keyword, 500, "loser_detail"),
          makeItem("BUILTIN_COL", CompletionKind::Column, 300, "duplicate_of_existing"),
          makeItem("UNIQUE_TAGGED", CompletionKind::Keyword, 90, "tagged")},
      nullptr, "beta"));

  CompletionContributorContext ctx;
  ctx.profile = DialectProfile{Dialect::MySQL};
  std::vector<CompletionItem> items;
  items.push_back(makeItem("builtin_col", CompletionKind::Column, 120, "existing"));

  const std::size_t added = registry.runPipeline(ctx, items);
  assert(added == 2); // Keyword + Function from winner; loser duplicate suppressed; tagged skipped.
  assert(items.size() == 3);

  auto kwIt = std::find_if(items.begin(), items.end(), [](const CompletionItem &item) {
    return item.kind == CompletionKind::Keyword && item.label == "CUSTOM_KW";
  });
  assert(kwIt != items.end());
  assert(kwIt->detail == "winner_detail");
  assert(containsItem(items, "CUSTOM_KW", CompletionKind::Function));
  assert(!containsItem(items, "UNIQUE_TAGGED", CompletionKind::Keyword));

  // Unregistering removes contributor cleanly.
  assert(registry.unregisterContributor("winner"));
  assert(!registry.unregisterContributor("winner"));
  assert(registry.count() == 1);

  ctx.tags.push_back("beta");
  std::vector<CompletionItem> items2;
  assert(registry.runPipeline(ctx, items2) == 3);
  assert(containsItem(items2, "UNIQUE_TAGGED", CompletionKind::Keyword));
}

void testHelperFactoryContributors() {
  CompletionContributorRegistry registry;
  registry.registerContributor(makeStaticKeywordContributor(
      "duck_kw", {"QUALIFY", "SUMMARIZE", "PIVOT"},
      CompletionStage::DialectKeyword, 120, "duckdb kw", {Dialect::PostgreSQL}));
  registry.registerContributor(makeFunctionContributor(
      "duck_fn", {{"QUANTILE_DISC", "discrete quantile"}, {"COUNT_IF", "conditional count"}},
      CompletionStage::DialectPack, 130, {Dialect::PostgreSQL}));

  CompletionContributorContext pgCtx;
  pgCtx.profile = DialectProfile{Dialect::PostgreSQL};
  pgCtx.prefix = "qua";
  pgCtx.keywordCase = KeywordCase::Lower;

  std::vector<CompletionItem> items;
  const std::size_t added = registry.runPipeline(pgCtx, items);
  assert(added == 2);
  assert(containsItem(items, "qualify", CompletionKind::Keyword));
  auto fnIt = std::find_if(items.begin(), items.end(), [](const CompletionItem &item) {
    return item.label == "QUANTILE_DISC";
  });
  assert(fnIt != items.end());
  assert(fnIt->insertText == "QUANTILE_DISC()");
  assert(fnIt->cursor == std::string("QUANTILE_DISC(").size());

  // Non-matching dialect must produce nothing.
  CompletionContributorContext mysqlCtx;
  mysqlCtx.profile = DialectProfile{Dialect::MySQL};
  mysqlCtx.prefix = "qua";
  std::vector<CompletionItem> otherItems;
  assert(registry.runPipeline(mysqlCtx, otherItems) == 0);
}

void testEndToEndCompleteSqlIntegration() {
  auto kw = makeStaticKeywordContributor(
      "test_e2e_kw", {"ZEPPELIN_MODE"}, CompletionStage::Fallback, 260, "test contributor kw");
  auto fn = makeFunctionContributor(
      "test_e2e_fn", {{"ZEPPELIN_HASH", "custom hash"}}, CompletionStage::Fallback, 250);
  ScopedGlobalContributor guardKw(std::move(kw));
  ScopedGlobalContributor guardFn(std::move(fn));

  const std::string sql = "SELECT ZEPP";
  CompletionOptions opts;
  opts.keywordCase = KeywordCase::Upper;
  const CompletionResult res = completeSql(Dialect::PostgreSQL, sql, sql.size(), nullptr, {}, opts);
  assert(!res.suppressed);
  assert(containsItem(res.items, "ZEPPELIN_MODE", CompletionKind::Keyword));
  assert(containsItem(res.items, "ZEPPELIN_HASH", CompletionKind::Function));

  // Verify contributor does not leak into comments/suppressed contexts.
  const std::string commentSql = "SELECT 1 -- ZEPP";
  const CompletionResult suppressed =
      completeSql(Dialect::PostgreSQL, commentSql, commentSql.size(), nullptr, {}, opts);
  assert(suppressed.suppressed);
  assert(!containsItem(suppressed.items, "ZEPPELIN_MODE", CompletionKind::Keyword));
}

void testConcurrentRegistryAccess() {
  CompletionContributorRegistry registry;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      const std::string id = "worker_" + std::to_string(t);
      for (int i = 0; i < 20; ++i) {
        registry.registerContributor(std::make_shared<RecordingContributor>(
            id, CompletionStage::Fallback, i,
            std::vector<CompletionItem>{makeItem("ITEM_" + std::to_string(t), CompletionKind::Keyword, i)}));
        CompletionContributorContext ctx;
        ctx.profile = DialectProfile{Dialect::SQLite};
        std::vector<CompletionItem> items;
        registry.runPipeline(ctx, items, 16);
        (void)registry.count();
        registry.unregisterContributor(id);
      }
    });
  }
  for (auto &th : threads) th.join();
  assert(registry.count() == 0);
}

} // namespace

int main() {
  testRegistrationAndOrdering();
  testDuplicateSuppressionAndUnregister();
  testHelperFactoryContributors();
  testEndToEndCompleteSqlIntegration();
  testConcurrentRegistryAccess();
  std::cout << "completion_contributors_test: ALL PASSED\n";
  return 0;
}
