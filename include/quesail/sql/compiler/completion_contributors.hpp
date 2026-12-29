// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

// Read-only snapshot handed to pluggable completion contributors.
// Contains no Qt types and never mutates editor state or catalog data.
struct CompletionContributorContext {
  DialectProfile profile{};
  std::string_view source;
  std::size_t cursor = 0;
  std::string_view prefix;
  SourceRange replacement{};
  CompletionSiteKind siteKind = CompletionSiteKind::Unknown;
  std::vector<std::string> visibleTables;
  std::string expectedTypeName;
  const CatalogSnapshot *catalog = nullptr;
  std::vector<std::string> tags;
  KeywordCase keywordCase = KeywordCase::Upper;
  bool automatic = false;

  bool hasTag(std::string_view tag) const noexcept {
    for (const auto &entry : tags) {
      if (entry == tag) return true;
    }
    return false;
  }
};

// Pluggable contributor interface for extending SQL completion without
// modifying Completer internals.
class ICompletionContributor {
public:
  virtual ~ICompletionContributor() = default;
  virtual std::string_view id() const = 0;
  virtual CompletionStage stage() const { return CompletionStage::Fallback; }
  // Higher priority executes and ranks first within the same stage.
  virtual int priority() const { return 0; }
  virtual bool supports(const CompletionContributorContext &ctx) const {
    (void)ctx;
    return true;
  }
  virtual void contribute(const CompletionContributorContext &ctx,
                          std::vector<CompletionItem> &out) const = 0;
};

// Thread-safe registry that runs registered contributors in deterministic
// (stage ascending, priority descending, id ascending) order with
// case-insensitive (label, kind) deduplication.
class CompletionContributorRegistry {
public:
  CompletionContributorRegistry() = default;

  CompletionContributorRegistry(const CompletionContributorRegistry &) = delete;
  CompletionContributorRegistry &operator=(const CompletionContributorRegistry &) = delete;

  bool registerContributor(std::shared_ptr<ICompletionContributor> contributor);
  bool unregisterContributor(std::string_view id);
  void clear();

  std::vector<std::shared_ptr<ICompletionContributor>> orderedContributors() const;
  std::size_t count() const;

  // Executes all supporting contributors against ctx, deduplicates case-
  // insensitively on (label, kind) preserving existing entries and higher-
  // priority contributors, sorts by priority/label/detail, and caps to
  // maxItems. Returns the number of newly appended items.
  std::size_t runPipeline(const CompletionContributorContext &ctx,
                          std::vector<CompletionItem> &items,
                          std::size_t maxItems = 256) const;

private:
  struct Entry {
    std::string id;
    CompletionStage stage = CompletionStage::Fallback;
    int priority = 0;
    std::shared_ptr<ICompletionContributor> contributor;
  };

  mutable std::mutex mutex_;
  std::vector<Entry> entries_;
};

// Process-wide contributor registry invoked automatically by completeSql().
CompletionContributorRegistry &globalCompletionContributorRegistry();

// Helper factory: registers a case-aware static keyword list filtered by
// ctx.prefix and optional dialect allow-list.
std::shared_ptr<ICompletionContributor> makeStaticKeywordContributor(
    std::string id,
    std::vector<std::string> keywords,
    CompletionStage stage = CompletionStage::DialectKeyword,
    int priority = 100,
    std::string detail = "keyword",
    std::vector<Dialect> allowedDialects = {});

// Helper factory: registers a static function list ({name, detail}) that
// inserts "name()" with the caret placed inside parentheses.
std::shared_ptr<ICompletionContributor> makeFunctionContributor(
    std::string id,
    std::vector<std::pair<std::string, std::string>> functions,
    CompletionStage stage = CompletionStage::DialectPack,
    int priority = 110,
    std::vector<Dialect> allowedDialects = {});

} // namespace quesail::sql::compiler
