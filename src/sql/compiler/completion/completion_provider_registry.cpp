#include "quesail/sql/compiler/completion_provider.hpp"
#include <algorithm>
#include <mutex>

namespace quesail::sql::compiler {

void registerBuiltInCompletionProviders(CompletionProviderRegistry &registry);

namespace {

std::size_t stageIndex(CompletionStage stage) noexcept {
  return static_cast<std::size_t>(stage);
}

bool entryLess(const std::shared_ptr<const ICompletionProvider> &a,
               const std::shared_ptr<const ICompletionProvider> &b) {
  if (a->priority() != b->priority()) return a->priority() > b->priority();
  return a->id() < b->id();
}

} // namespace

CompletionProviderRegistry &CompletionProviderRegistry::instance() {
  static CompletionProviderRegistry registry;
  static std::once_flag initFlag;
  std::call_once(initFlag, [&]() { registerBuiltInCompletionProviders(registry); });
  return registry;
}

std::string_view CompletionProviderRegistry::stageName(CompletionStage stage) noexcept {
  switch (stage) {
  case CompletionStage::PreDispatch:
    return "pre_dispatch";
  case CompletionStage::EarlySite:
    return "early_site";
  case CompletionStage::ClauseGrammar:
    return "clause_grammar";
  case CompletionStage::PredicateOperator:
    return "predicate_operator";
  case CompletionStage::TailContinuation:
    return "tail_continuation";
  case CompletionStage::CstClause:
    return "cst_clause";
  case CompletionStage::ScopeSymbols:
    return "scope_symbols";
  case CompletionStage::JoinHints:
    return "join_hints";
  case CompletionStage::DialectKeyword:
    return "dialect_keyword";
  case CompletionStage::DialectPack:
    return "dialect_pack";
  case CompletionStage::Snippets:
    return "snippets";
  case CompletionStage::Fallback:
    return "fallback";
  }
  return "unknown";
}

bool CompletionProviderRegistry::registerProvider(
    std::shared_ptr<const ICompletionProvider> provider) {
  if (!provider || provider->id().empty()) return false;
  const std::string key(provider->id());
  const CompletionStage stage = provider->stage();
  const int priority = provider->priority();
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(providers_.begin(), providers_.end(),
                         [&](const Entry &e) { return e.id == key; });
  if (it != providers_.end()) {
    it->stage = stage;
    it->priority = priority;
    it->provider = std::move(provider);
  } else {
    providers_.push_back(Entry{key, stage, priority, std::move(provider)});
  }
  std::stable_sort(providers_.begin(), providers_.end(),
                   [](const Entry &a, const Entry &b) {
                     if (stageIndex(a.stage) != stageIndex(b.stage))
                       return stageIndex(a.stage) < stageIndex(b.stage);
                     return entryLess(a.provider, b.provider);
                   });
  return true;
}

bool CompletionProviderRegistry::unregisterProvider(std::string_view id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto before = providers_.size();
  providers_.erase(std::remove_if(providers_.begin(), providers_.end(),
                                  [&](const Entry &e) { return e.id == id; }),
                   providers_.end());
  return providers_.size() != before;
}

std::vector<std::string> CompletionProviderRegistry::registeredProviderIds() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> ids;
  ids.reserve(providers_.size());
  for (const auto &entry : providers_) ids.push_back(entry.id);
  std::sort(ids.begin(), ids.end());
  return ids;
}

bool CompletionProviderRegistry::runStage(
    CompletionStage stage,
    const CompletionContext &ctx,
    CompletionSink &sink,
    std::vector<CompletionProviderTrace> *trace) const {
  std::vector<std::shared_ptr<const ICompletionProvider>> snapshot;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &entry : providers_) {
      if (entry.stage == stage) snapshot.push_back(entry.provider);
    }
  }
  bool anyActivity = false;
  for (const auto &provider : snapshot) {
    sink.checkBudget();
    const std::size_t beforeCount = sink.emittedCount();
    const bool claimedBefore = sink.isClaimed();
    provider->provide(ctx, sink);
    const bool produced = sink.emittedCount() > beforeCount;
    const bool claimedNow = sink.isClaimed() && !claimedBefore;
    if (produced || claimedNow) anyActivity = true;
    if (trace && (produced || claimedNow)) {
      trace->push_back(CompletionProviderTrace{
          std::string(provider->id()),
          std::string(stageName(stage)),
          produced || sink.isClaimed()});
    }
    if (sink.isClaimed()) break;
  }
  return anyActivity;
}

CompletionProviderRegistry::ExpectedTypeHint
CompletionProviderRegistry::inferExpectedType(const CompletionContext &ctx) const {
  return inferExpectedCompletionType(ctx);
}

void CompletionProviderRegistry::rankCandidates(const ExpectedTypeHint &hint,
                                                std::vector<CompletionItem> &items,
                                                std::string_view prefix) const {
  applyExpectedTypeRanking(hint, items, prefix);
}

} // namespace quesail::sql::compiler
