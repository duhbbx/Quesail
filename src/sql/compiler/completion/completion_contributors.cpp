// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/completion_contributors.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

unsigned char lowerAscii(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
}

unsigned char upperAscii(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<unsigned char>(c - ('a' - 'A')) : c;
}

std::string foldLower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) out.push_back(static_cast<char>(lowerAscii(c)));
  return out;
}

std::string applyKeywordCase(std::string_view word, KeywordCase mode) {
  if (mode == KeywordCase::Preserve) return std::string(word);
  std::string out;
  out.reserve(word.size());
  for (unsigned char c : word) {
    out.push_back(static_cast<char>(mode == KeywordCase::Lower ? lowerAscii(c) : upperAscii(c)));
  }
  return out;
}

bool startsWithCaseInsensitive(std::string_view candidate, std::string_view prefix) noexcept {
  if (prefix.empty()) return true;
  if (prefix.size() > candidate.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (lowerAscii(static_cast<unsigned char>(candidate[i])) !=
        lowerAscii(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

bool dialectAllowed(const std::vector<Dialect> &allowed, Dialect active) noexcept {
  if (allowed.empty()) return true;
  return std::find(allowed.begin(), allowed.end(), active) != allowed.end();
}

std::size_t stageOrder(CompletionStage stage) noexcept {
  return static_cast<std::size_t>(stage);
}

std::string dedupKey(CompletionKind kind, std::string_view label) {
  std::string key = std::to_string(static_cast<int>(kind));
  key.push_back(':');
  key.reserve(key.size() + label.size());
  for (unsigned char c : label) key.push_back(static_cast<char>(lowerAscii(c)));
  return key;
}

bool itemRanksBefore(const CompletionItem &a, const CompletionItem &b) noexcept {
  if (a.priority != b.priority) return a.priority > b.priority;
  const std::size_t common = std::min(a.label.size(), b.label.size());
  for (std::size_t i = 0; i < common; ++i) {
    const unsigned char ca = lowerAscii(static_cast<unsigned char>(a.label[i]));
    const unsigned char cb = lowerAscii(static_cast<unsigned char>(b.label[i]));
    if (ca != cb) return ca < cb;
  }
  if (a.label.size() != b.label.size()) return a.label.size() < b.label.size();
  return a.detail < b.detail;
}

class StaticKeywordContributor final : public ICompletionContributor {
public:
  StaticKeywordContributor(std::string id,
                           std::vector<std::string> keywords,
                           CompletionStage stage,
                           int priority,
                           std::string detail,
                           std::vector<Dialect> allowedDialects)
      : id_(std::move(id)),
        keywords_(std::move(keywords)),
        stage_(stage),
        priority_(priority),
        detail_(std::move(detail)),
        allowedDialects_(std::move(allowedDialects)) {}

  std::string_view id() const override { return id_; }
  CompletionStage stage() const override { return stage_; }
  int priority() const override { return priority_; }

  bool supports(const CompletionContributorContext &ctx) const override {
    return dialectAllowed(allowedDialects_, ctx.profile.dialect);
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    for (const auto &raw : keywords_) {
      if (raw.empty() || !startsWithCaseInsensitive(raw, ctx.prefix)) continue;
      const std::string text = applyKeywordCase(raw, ctx.keywordCase);
      CompletionItem item;
      item.label = text;
      item.insertText = text;
      item.detail = detail_;
      item.kind = CompletionKind::Keyword;
      item.replacement = ctx.replacement;
      item.cursor = text.size();
      item.selection = 0;
      item.priority = priority_;
      if (!ctx.prefix.empty() && foldLower(raw) == foldLower(ctx.prefix)) {
        item.priority += 20;
      }
      out.push_back(std::move(item));
    }
  }

private:
  std::string id_;
  std::vector<std::string> keywords_;
  CompletionStage stage_;
  int priority_;
  std::string detail_;
  std::vector<Dialect> allowedDialects_;
};

class StaticFunctionContributor final : public ICompletionContributor {
public:
  StaticFunctionContributor(std::string id,
                            std::vector<std::pair<std::string, std::string>> functions,
                            CompletionStage stage,
                            int priority,
                            std::vector<Dialect> allowedDialects)
      : id_(std::move(id)),
        functions_(std::move(functions)),
        stage_(stage),
        priority_(priority),
        allowedDialects_(std::move(allowedDialects)) {}

  std::string_view id() const override { return id_; }
  CompletionStage stage() const override { return stage_; }
  int priority() const override { return priority_; }

  bool supports(const CompletionContributorContext &ctx) const override {
    return dialectAllowed(allowedDialects_, ctx.profile.dialect);
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    for (const auto &entry : functions_) {
      if (entry.first.empty() || !startsWithCaseInsensitive(entry.first, ctx.prefix)) continue;
      CompletionItem item;
      item.label = entry.first;
      item.insertText = entry.first + "()";
      item.detail = entry.second;
      item.kind = CompletionKind::Function;
      item.replacement = ctx.replacement;
      item.cursor = entry.first.size() + 1;
      item.selection = 0;
      item.priority = priority_;
      if (!ctx.prefix.empty() && foldLower(entry.first) == foldLower(ctx.prefix)) {
        item.priority += 20;
      }
      out.push_back(std::move(item));
    }
  }

private:
  std::string id_;
  std::vector<std::pair<std::string, std::string>> functions_;
  CompletionStage stage_;
  int priority_;
  std::vector<Dialect> allowedDialects_;
};

} // namespace

bool CompletionContributorRegistry::registerContributor(
    std::shared_ptr<ICompletionContributor> contributor) {
  if (!contributor || contributor->id().empty()) return false;
  const std::string key(contributor->id());
  const CompletionStage stage = contributor->stage();
  const int priority = contributor->priority();
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(entries_.begin(), entries_.end(),
                         [&](const Entry &e) { return e.id == key; });
  if (it != entries_.end()) {
    it->stage = stage;
    it->priority = priority;
    it->contributor = std::move(contributor);
  } else {
    entries_.push_back(Entry{key, stage, priority, std::move(contributor)});
  }
  std::stable_sort(entries_.begin(), entries_.end(),
                   [](const Entry &a, const Entry &b) {
                     if (stageOrder(a.stage) != stageOrder(b.stage)) {
                       return stageOrder(a.stage) < stageOrder(b.stage);
                     }
                     if (a.priority != b.priority) return a.priority > b.priority;
                     return a.id < b.id;
                   });
  return true;
}

bool CompletionContributorRegistry::unregisterContributor(std::string_view id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::size_t before = entries_.size();
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const Entry &e) { return e.id == id; }),
                 entries_.end());
  return entries_.size() != before;
}

void CompletionContributorRegistry::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
}

std::vector<std::shared_ptr<ICompletionContributor>>
CompletionContributorRegistry::orderedContributors() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::shared_ptr<ICompletionContributor>> out;
  out.reserve(entries_.size());
  for (const auto &entry : entries_) out.push_back(entry.contributor);
  return out;
}

std::size_t CompletionContributorRegistry::count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

std::size_t CompletionContributorRegistry::runPipeline(
    const CompletionContributorContext &ctx,
    std::vector<CompletionItem> &items,
    std::size_t maxItems) const {
  const auto contributors = orderedContributors();
  if (contributors.empty()) return 0;

  std::unordered_set<std::string> seen;
  seen.reserve(items.size() + 32);
  for (const auto &existing : items) {
    seen.insert(dedupKey(existing.kind, existing.label));
  }

  std::size_t added = 0;
  std::vector<CompletionItem> staged;
  for (const auto &contributor : contributors) {
    if (!contributor || !contributor->supports(ctx)) continue;
    staged.clear();
    contributor->contribute(ctx, staged);
    for (auto &item : staged) {
      if (item.label.empty()) continue;
      if (!seen.insert(dedupKey(item.kind, item.label)).second) continue;
      if (item.replacement.begin == 0 && item.replacement.end == 0 &&
          (ctx.replacement.begin != 0 || ctx.replacement.end != 0)) {
        item.replacement = ctx.replacement;
      }
      if (item.cursor == std::string::npos) {
        item.cursor = item.insertText.size();
      }
      items.push_back(std::move(item));
      ++added;
    }
  }

  if (added > 0) {
    std::stable_sort(items.begin(), items.end(), itemRanksBefore);
  }
  if (maxItems > 0 && items.size() > maxItems) {
    items.resize(maxItems);
  }
  return added;
}

CompletionContributorRegistry &globalCompletionContributorRegistry() {
  static CompletionContributorRegistry registry;
  return registry;
}

std::shared_ptr<ICompletionContributor> makeStaticKeywordContributor(
    std::string id,
    std::vector<std::string> keywords,
    CompletionStage stage,
    int priority,
    std::string detail,
    std::vector<Dialect> allowedDialects) {
  return std::make_shared<StaticKeywordContributor>(
      std::move(id), std::move(keywords), stage, priority, std::move(detail),
      std::move(allowedDialects));
}

std::shared_ptr<ICompletionContributor> makeFunctionContributor(
    std::string id,
    std::vector<std::pair<std::string, std::string>> functions,
    CompletionStage stage,
    int priority,
    std::vector<Dialect> allowedDialects) {
  return std::make_shared<StaticFunctionContributor>(
      std::move(id), std::move(functions), stage, priority,
      std::move(allowedDialects));
}

} // namespace quesail::sql::compiler
