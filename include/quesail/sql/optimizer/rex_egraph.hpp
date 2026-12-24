// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/rex.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

using EClassId = std::uint32_t;
inline constexpr EClassId kInvalidEClass = 0xFFFFFFFFu;

struct ENode {
  RexKind kind = RexKind::Null;
  std::int64_t intValue = 0;
  double doubleValue = 0.0;
  bool boolValue = false;
  std::string text;
  std::size_t inputOrdinal = 0;
  bool nullable = true;
  compiler::TypeFamily typeFamily = compiler::TypeFamily::Unknown;
  std::vector<EClassId> children;

  bool operator==(const ENode &o) const noexcept;
};

struct ENodeHash {
  std::size_t operator()(const ENode &n) const noexcept;
};

struct EGraphLimits {
  std::size_t maxIterations = 8;
  std::size_t maxENodes = 2048;
  std::size_t maxEClasses = 1024;
};

struct EGraphStats {
  std::size_t iterations = 0;
  std::size_t eClasses = 0;
  std::size_t eNodes = 0;
  std::size_t unionsApplied = 0;
  bool saturated = false;
};

/**
 * Lightweight bounded equality-saturation E-Graph for RexArena expressions.
 * Encodes arithmetic identities, commutativity, De Morgan laws, boolean
 * absorption, comparison negation, and integer/boolean constant folding.
 */
class RexEGraph {
public:
  EClassId addRex(const RexArena &arena, RexId id);
  EClassId addNode(ENode node);
  EClassId find(EClassId id) const;
  EClassId merge(EClassId a, EClassId b);
  void rebuild();
  EGraphStats saturate(const EGraphLimits &limits = {});
  bool areEquivalent(EClassId a, EClassId b) const;
  RexId extractBest(EClassId root, RexArena &outArena) const;

  std::size_t eClassCount() const;
  std::size_t eNodeCount() const { return memo_.size(); }

private:
  struct EClass {
    std::vector<ENode> nodes;
    std::vector<std::pair<ENode, EClassId>> parents;
  };

  ENode canonicalize(const ENode &n) const;
  bool isIntZero(EClassId id) const;
  bool isIntOne(EClassId id) const;
  bool isBoolConst(EClassId id, bool value) const;
  bool getIntConst(EClassId id, std::int64_t &out) const;
  std::uint64_t nodeCost(const ENode &n) const;

  std::vector<EClassId> parent_;
  std::vector<EClass> classes_;
  std::unordered_map<ENode, EClassId, ENodeHash> memo_;
  std::vector<EClassId> worklist_;
  std::size_t unionsApplied_ = 0;
};

RexId simplifyRexWithEGraph(RexArena &arena,
                            RexId root,
                            const EGraphLimits &limits = {},
                            EGraphStats *statsOut = nullptr);

} // namespace quesail::sql::optimizer
