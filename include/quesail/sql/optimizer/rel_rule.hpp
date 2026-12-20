// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

// Lightweight Calcite-inspired declarative relational pattern matcher.
// Matches node kind, child pattern tree, arity, and optional predicate guards
// without requiring giant switch statements for new optimizer rules.
struct RelPattern {
  std::optional<RelKind> kind;
  std::vector<RelPattern> children;
  bool exactArity = false;
  std::function<bool(const LogicalPlan &, RelId)> predicate;

  static RelPattern any() { return RelPattern{}; }
  static RelPattern op(RelKind k) {
    RelPattern p;
    p.kind = k;
    return p;
  }
  static RelPattern op(RelKind k, std::vector<RelPattern> childPatterns, bool exact = true) {
    RelPattern p;
    p.kind = k;
    p.children = std::move(childPatterns);
    p.exactArity = exact;
    return p;
  }
  RelPattern &where(std::function<bool(const LogicalPlan &, RelId)> pred) {
    predicate = std::move(pred);
    return *this;
  }
};

struct RelMatch {
  RelId root = 0;
  std::vector<RelId> children;
  // Pre-order captured RelIds corresponding to the matched pattern nodes.
  std::vector<RelId> captures;
};

bool matchRelPattern(const LogicalPlan &plan, RelId id, const RelPattern &pattern, RelMatch &out);

struct RelRuleContext {
  LogicalPlan &plan;
  std::function<RelId(RelNode)> appendNode;
  std::size_t maxNodes = 4096;
};

struct RelRule {
  std::string name;
  std::string category;
  std::string reason;
  RelPattern pattern;
  bool enabledByDefault = true;
  std::function<RelId(RelRuleContext &, const RelMatch &)> apply;
};

struct RelRuleStat {
  std::string name;
  std::uint64_t attempts = 0;
  std::uint64_t hits = 0;
  double elapsedMicros = 0.0;
};

struct RelRuleRunResult {
  RelId root = 0;
  std::size_t passes = 0;
  std::size_t totalHits = 0;
  std::vector<RuleEvent> events;
  std::vector<RelRuleStat> stats;
};

class RelRuleRegistry {
public:
  void registerRule(RelRule rule);
  const RelRule *find(std::string_view name) const;
  const std::vector<RelRule> &rules() const { return rules_; }
  bool setEnabled(std::string_view name, bool enabled);
  bool isEnabled(std::string_view name) const;

  RelId applyNamedRule(RelRuleContext &ctx, RelId id, std::string_view name) const;
  RelId applyNode(RelRuleContext &ctx, RelId id,
                  std::vector<RuleEvent> *events = nullptr,
                  std::unordered_map<std::string, RelRuleStat> *stats = nullptr) const;

  RelRuleRunResult runFixedPoint(RelRuleContext &ctx, RelId root,
                                 std::size_t maxPasses = 4) const;

private:
  std::vector<RelRule> rules_;
  std::unordered_map<std::string, std::size_t> nameIndex_;
  std::unordered_map<std::string, bool> enabled_;
  std::unordered_map<int, std::vector<std::size_t>> kindIndex_;
  std::vector<std::size_t> wildcardRules_;
};

void registerBuiltinDeclarativeRules(RelRuleRegistry &registry);
void registerExtendedDeclarativeRules(RelRuleRegistry &registry);
RelRuleRegistry defaultDeclarativeRelRules();
const RelRuleRegistry &sharedDeclarativeRelRules();

} // namespace quesail::sql::optimizer
