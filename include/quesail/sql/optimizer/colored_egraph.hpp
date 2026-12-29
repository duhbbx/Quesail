// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

using ColorId = std::uint8_t;
using ColorMask = std::uint64_t;
inline constexpr ColorMask kAllColorsMask = ~0ULL;
inline constexpr std::size_t kMaxColors = 64;
inline constexpr ColorId kInvalidColor = 0xFFu;

enum class ColorKind {
  Assumption,
  TargetDialect,
  BranchCondition,
};

struct ColorDescriptor {
  ColorId id = 0;
  ColorKind kind = ColorKind::Assumption;
  std::string name;
  std::string description;
  std::optional<compiler::DialectProfile> targetDialect;
};

struct ColoredENode {
  RelENode node;
  ColorMask validColors = kAllColorsMask;
};

struct ColoredEGraphStats {
  std::size_t colorsRegistered = 0;
  std::size_t baseClasses = 0;
  std::size_t totalColoredNodes = 0;
  std::size_t baseUnions = 0;
  std::size_t coloredUnions = 0;
  std::size_t coloredCongruenceMerges = 0;
};

struct DialectExtractionOutcome {
  ColorId color = 0;
  compiler::DialectProfile target{};
  double bestCost = 0.0;
  std::size_t selectedNodes = 0;
  LogicalPlan plan;
};

/**
 * 64-Color Bitmask Colored Relational E-Graph.
 *
 * Shares a single unconditional RelEGraph base across up to 64 independent
 * color overlays (assumptions, target dialects, or branch conditions).
 * Each color overlay stores only a compact union-find parent array while
 * color-specific E-Nodes carry a 64-bit validity mask, enabling isolated
 * per-color merges, exact colored congruence closure, and single-graph
 * multi-dialect extraction without duplicating the base E-Graph.
 */
class ColoredRelEGraph {
public:
  ColoredRelEGraph() = default;

  ColorId registerColor(std::string name,
                        ColorKind kind,
                        std::string description = {},
                        std::optional<compiler::DialectProfile> targetDialect = std::nullopt);
  const std::vector<ColorDescriptor> &colors() const noexcept { return colors_; }

  EClassId addPlan(const LogicalPlan &plan,
                   RelId root,
                   const compiler::CatalogSnapshot *catalog = nullptr);
  EClassId addNode(RelENode node, ColorMask validColors = kAllColorsMask);

  EClassId findBase(EClassId id) const;
  EClassId findInColor(EClassId id, ColorId color) const;

  EClassId mergeBase(EClassId a, EClassId b);
  EClassId mergeInColor(EClassId a, EClassId b, ColorId color);
  void mergeInColors(EClassId a, EClassId b, ColorMask mask);

  bool areEquivalentBase(EClassId a, EClassId b) const;
  bool areEquivalentInColor(EClassId a, EClassId b, ColorId color) const;

  void rebuildBase();
  std::size_t rebuildColor(ColorId color);
  std::size_t rebuildAllColors();

  ColoredEGraphStats saturateBaseAndColors(const RelEGraphLimits &limits = {});

  DialectExtractionOutcome extractBestForColor(
      EClassId root,
      const LogicalPlan &basePlan,
      ColorId color,
      compiler::DialectProfile target,
      const RelDialectCostModel *customCost = nullptr) const;

  std::vector<DialectExtractionOutcome> extractBestAcrossDialects(
      EClassId root,
      const LogicalPlan &basePlan,
      const std::vector<compiler::DialectProfile> &targets) const;

  ColoredEGraphStats stats() const;

  RelEGraph &baseEGraph() noexcept { return base_; }
  const RelEGraph &baseEGraph() const noexcept { return base_; }

private:
  struct ColoredNodeRecord {
    ColoredENode colored;
    EClassId classId = kInvalidEClass;
  };

  void ensureClassCapacity(std::size_t baseClassCount);
  void syncAllBaseEquivalencesToColors();
  bool isValidClassId(EClassId id) const noexcept;
  EClassId parentInColor(EClassId id, ColorId color) const noexcept;
  void setParentInColor(EClassId id, EClassId parent, ColorId color) noexcept;
  EClassId unionInColorInternal(EClassId a, EClassId b, ColorId color);
  RelENode canonicalizeForBase(const RelENode &n) const;
  RelENode canonicalizeForColor(const RelENode &n, ColorId color) const;
  std::size_t denseSlot(EClassId id, std::size_t baseCount) const noexcept;

  RelEGraph base_;
  std::vector<ColorDescriptor> colors_;
  std::array<std::vector<EClassId>, kMaxColors> colorParents_;
  std::array<std::vector<EClassId>, kMaxColors> extraColorParents_;
  std::vector<ColoredNodeRecord> coloredNodes_;
  std::size_t extraClassCount_ = 0;
  std::size_t baseUnions_ = 0;
  std::size_t coloredUnions_ = 0;
  std::size_t coloredCongruenceMerges_ = 0;
};

} // namespace quesail::sql::optimizer
