// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <unordered_map>
#include <utility>

namespace quesail::sql::optimizer {
namespace {

// Reserve bit 31 to partition color-only E-Classes cleanly from base_.
inline constexpr EClassId kColoredClassBit = 0x80000000u;
inline constexpr std::size_t kMaxRebuildRounds = 64;
inline constexpr std::size_t kMaxExportDepth = 64;
inline constexpr std::size_t kMaxRexExportDepth = 48;

inline bool isColoredClass(EClassId id) noexcept {
  return id != kInvalidEClass && (id & kColoredClassBit) != 0;
}

inline std::size_t coloredClassIndex(EClassId id) noexcept {
  return static_cast<std::size_t>(id & ~kColoredClassBit);
}

inline EClassId makeColoredClassId(std::size_t index) noexcept {
  return kColoredClassBit | static_cast<EClassId>(index);
}

inline bool isValidColor(ColorId color, std::size_t registeredCount) noexcept {
  return static_cast<std::size_t>(color) < kMaxColors &&
         static_cast<std::size_t>(color) < registeredCount;
}

inline bool nodeReferencesColoredClass(const RelENode &n) noexcept {
  for (EClassId ch : n.children) {
    if (isColoredClass(ch)) return true;
  }
  return false;
}

inline void normalizeNodePredicates(RelENode &node) {
  if (node.kind == RelKind::Filter || node.kind == RelKind::Join) {
    std::sort(node.predicates.begin(), node.predicates.end());
    node.predicates.erase(std::unique(node.predicates.begin(), node.predicates.end()),
                          node.predicates.end());
  }
}

RexId exportRexFromArena(const RexArena &srcArena,
                         RexId id,
                         RexArena &outArena,
                         const std::vector<ColumnRef> &childOutputs,
                         std::unordered_map<RexId, RexId> &cache,
                         std::size_t depth = 0) {
  if (id == 0 || id >= srcArena.nodes.size() || depth > kMaxRexExportDepth) return 0;
  const auto it = cache.find(id);
  if (it != cache.end()) return it->second;

  RexNode out = srcArena.get(id);
  if (out.kind == RexKind::InputRef && out.inputOrdinal < childOutputs.size()) {
    out.column = childOutputs[out.inputOrdinal];
  }
  out.args.clear();
  const RexNode &src = srcArena.get(id);
  out.args.reserve(src.args.size());
  for (RexId a : src.args) {
    const RexId ea = exportRexFromArena(srcArena, a, outArena, childOutputs, cache, depth + 1);
    if (ea == 0) return 0;
    out.args.push_back(ea);
  }
  const RexId res = outArena.intern(std::move(out));
  cache.emplace(id, res);
  return res;
}

} // namespace

ColorId ColoredRelEGraph::registerColor(
    std::string name,
    ColorKind kind,
    std::string description,
    std::optional<compiler::DialectProfile> targetDialect) {
  if (colors_.size() >= kMaxColors) return kInvalidColor;

  const ColorId id = static_cast<ColorId>(colors_.size());
  ColorDescriptor desc;
  desc.id = id;
  desc.kind = kind;
  desc.name = std::move(name);
  desc.description = std::move(description);
  desc.targetDialect = targetDialect;
  colors_.push_back(std::move(desc));

  // Seed the new color overlay with every existing unconditional base equivalence.
  const std::size_t baseCount = base_.rawClassCount();
  colorParents_[id].resize(baseCount);
  for (std::size_t i = 0; i < baseCount; ++i) {
    colorParents_[id][i] = base_.find(static_cast<EClassId>(i));
  }
  extraColorParents_[id].resize(extraClassCount_);
  for (std::size_t i = 0; i < extraClassCount_; ++i) {
    extraColorParents_[id][i] = makeColoredClassId(i);
  }
  return id;
}

void ColoredRelEGraph::ensureClassCapacity(std::size_t baseClassCount) {
  const std::size_t colorCount = colors_.size();
  for (std::size_t c = 0; c < colorCount; ++c) {
    auto &bp = colorParents_[c];
    if (bp.size() < baseClassCount) {
      const std::size_t oldSize = bp.size();
      bp.resize(baseClassCount);
      for (std::size_t i = oldSize; i < baseClassCount; ++i) {
        bp[i] = static_cast<EClassId>(i);
      }
    }
    auto &ep = extraColorParents_[c];
    if (ep.size() < extraClassCount_) {
      const std::size_t oldSize = ep.size();
      ep.resize(extraClassCount_);
      for (std::size_t i = oldSize; i < extraClassCount_; ++i) {
        ep[i] = makeColoredClassId(i);
      }
    }
  }
}

void ColoredRelEGraph::syncAllBaseEquivalencesToColors() {
  const std::size_t baseCount = base_.rawClassCount();
  ensureClassCapacity(baseCount);
  const std::size_t colorCount = colors_.size();
  for (std::size_t c = 0; c < colorCount; ++c) {
    const ColorId cid = static_cast<ColorId>(c);
    for (std::size_t i = 0; i < baseCount; ++i) {
      const EClassId id = static_cast<EClassId>(i);
      const EClassId root = base_.find(id);
      if (root != id) {
        unionInColorInternal(id, root, cid);
      }
    }
  }
}

bool ColoredRelEGraph::isValidClassId(EClassId id) const noexcept {
  if (id == kInvalidEClass) return false;
  if (isColoredClass(id)) {
    return coloredClassIndex(id) < extraClassCount_;
  }
  return static_cast<std::size_t>(id) < base_.rawClassCount();
}

EClassId ColoredRelEGraph::parentInColor(EClassId id, ColorId color) const noexcept {
  if (isColoredClass(id)) {
    const std::size_t idx = coloredClassIndex(id);
    if (idx < extraColorParents_[color].size()) {
      return extraColorParents_[color][idx];
    }
    return id;
  }
  const std::size_t idx = static_cast<std::size_t>(id);
  if (idx < colorParents_[color].size()) {
    return colorParents_[color][idx];
  }
  return base_.find(id);
}

void ColoredRelEGraph::setParentInColor(EClassId id, EClassId parent, ColorId color) noexcept {
  if (isColoredClass(id)) {
    const std::size_t idx = coloredClassIndex(id);
    if (idx < extraColorParents_[color].size()) {
      extraColorParents_[color][idx] = parent;
    }
    return;
  }
  const std::size_t idx = static_cast<std::size_t>(id);
  if (idx < colorParents_[color].size()) {
    colorParents_[color][idx] = parent;
  }
}

EClassId ColoredRelEGraph::unionInColorInternal(EClassId a, EClassId b, ColorId color) {
  EClassId ra = findInColor(a, color);
  EClassId rb = findInColor(b, color);
  if (ra == rb) return ra;
  // Prefer base representatives over color-only classes, then smaller id for determinism.
  if (isColoredClass(ra) && !isColoredClass(rb)) {
    std::swap(ra, rb);
  } else if (isColoredClass(ra) == isColoredClass(rb) && rb < ra) {
    std::swap(ra, rb);
  }
  setParentInColor(rb, ra, color);
  return ra;
}

RelENode ColoredRelEGraph::canonicalizeForBase(const RelENode &n) const {
  RelENode c = n;
  for (EClassId &ch : c.children) {
    ch = findBase(ch);
  }
  return c;
}

RelENode ColoredRelEGraph::canonicalizeForColor(const RelENode &n, ColorId color) const {
  RelENode c = n;
  for (EClassId &ch : c.children) {
    ch = findInColor(ch, color);
  }
  return c;
}

std::size_t ColoredRelEGraph::denseSlot(EClassId id, std::size_t baseCount) const noexcept {
  if (isColoredClass(id)) {
    return baseCount + coloredClassIndex(id);
  }
  return static_cast<std::size_t>(id);
}

EClassId ColoredRelEGraph::addPlan(const LogicalPlan &plan,
                                   RelId root,
                                   const compiler::CatalogSnapshot *catalog) {
  const EClassId id = base_.addPlan(plan, root, catalog);
  ensureClassCapacity(base_.rawClassCount());
  return id;
}

EClassId ColoredRelEGraph::addNode(RelENode node, ColorMask validColors) {
  if (validColors == 0) return kInvalidEClass;

  if (validColors == kAllColorsMask && !nodeReferencesColoredClass(node)) {
    const EClassId id = base_.addNode(std::move(node));
    ensureClassCapacity(base_.rawClassCount());
    return id;
  }

  normalizeNodePredicates(node);
  RelENode canon = canonicalizeForBase(node);

  for (auto &rec : coloredNodes_) {
    if (rec.colored.node == canon) {
      rec.colored.validColors |= validColors;
      return rec.classId;
    }
  }

  const EClassId id = makeColoredClassId(extraClassCount_++);
  ColoredNodeRecord rec;
  rec.colored.node = std::move(canon);
  rec.colored.validColors = validColors;
  rec.classId = id;
  coloredNodes_.push_back(std::move(rec));
  ensureClassCapacity(base_.rawClassCount());
  return id;
}

EClassId ColoredRelEGraph::findBase(EClassId id) const {
  if (id == kInvalidEClass) return kInvalidEClass;
  if (isColoredClass(id)) {
    return coloredClassIndex(id) < extraClassCount_ ? id : kInvalidEClass;
  }
  return base_.find(id);
}

EClassId ColoredRelEGraph::findInColor(EClassId id, ColorId color) const {
  if (id == kInvalidEClass) return kInvalidEClass;
  if (!isValidColor(color, colors_.size())) return findBase(id);
  if (!isValidClassId(id)) return id;

  EClassId cur = id;
  const std::size_t maxSteps = base_.rawClassCount() + extraClassCount_ + 1;
  for (std::size_t step = 0; step < maxSteps; ++step) {
    const EClassId p = parentInColor(cur, color);
    if (p == cur) return cur;
    cur = p;
  }
  return cur;
}

EClassId ColoredRelEGraph::mergeBase(EClassId a, EClassId b) {
  if (!isValidClassId(a) || !isValidClassId(b)) return kInvalidEClass;
  if (isColoredClass(a) || isColoredClass(b)) {
    return findBase(a);
  }
  ensureClassCapacity(base_.rawClassCount());
  const EClassId prevA = base_.find(a);
  const EClassId prevB = base_.find(b);
  const EClassId merged = base_.merge(a, b);
  if (prevA != prevB) {
    ++baseUnions_;
    const std::size_t colorCount = colors_.size();
    for (std::size_t c = 0; c < colorCount; ++c) {
      unionInColorInternal(a, b, static_cast<ColorId>(c));
    }
  }
  return merged;
}

EClassId ColoredRelEGraph::mergeInColor(EClassId a, EClassId b, ColorId color) {
  if (!isValidColor(color, colors_.size())) return kInvalidEClass;
  if (!isValidClassId(a) || !isValidClassId(b)) return kInvalidEClass;
  ensureClassCapacity(base_.rawClassCount());
  const EClassId ra = findInColor(a, color);
  const EClassId rb = findInColor(b, color);
  if (ra == rb) return ra;
  ++coloredUnions_;
  return unionInColorInternal(ra, rb, color);
}

void ColoredRelEGraph::mergeInColors(EClassId a, EClassId b, ColorMask mask) {
  if (mask == 0 || !isValidClassId(a) || !isValidClassId(b)) return;
  const std::size_t colorCount = colors_.size();
  for (std::size_t c = 0; c < colorCount; ++c) {
    if ((mask & (ColorMask{1} << c)) != 0) {
      mergeInColor(a, b, static_cast<ColorId>(c));
    }
  }
}

bool ColoredRelEGraph::areEquivalentBase(EClassId a, EClassId b) const {
  if (!isValidClassId(a) || !isValidClassId(b)) return false;
  return findBase(a) == findBase(b);
}

bool ColoredRelEGraph::areEquivalentInColor(EClassId a, EClassId b, ColorId color) const {
  if (!isValidColor(color, colors_.size())) return false;
  if (!isValidClassId(a) || !isValidClassId(b)) return false;
  return findInColor(a, color) == findInColor(b, color);
}

void ColoredRelEGraph::rebuildBase() {
  const std::size_t beforeClasses = base_.eClassCount();
  base_.rebuild();
  const std::size_t afterClasses = base_.eClassCount();
  if (beforeClasses > afterClasses) {
    baseUnions_ += (beforeClasses - afterClasses);
  }
  syncAllBaseEquivalencesToColors();
}

std::size_t ColoredRelEGraph::rebuildColor(ColorId color) {
  if (!isValidColor(color, colors_.size())) return 0;
  ensureClassCapacity(base_.rawClassCount());
  const ColorMask bit = ColorMask{1} << color;
  const std::size_t baseCount = base_.rawClassCount();
  const std::size_t maxRounds = std::min(kMaxRebuildRounds, baseCount + extraClassCount_ + 1);

  std::size_t totalMerges = 0;
  for (std::size_t round = 0; round < maxRounds; ++round) {
    std::unordered_map<RelENode, EClassId, RelENodeHash> signatures;
    std::vector<std::pair<EClassId, EClassId>> pending;

    for (std::size_t cid = 0; cid < baseCount; ++cid) {
      const EClassId baseId = static_cast<EClassId>(cid);
      if (base_.find(baseId) != baseId) continue;
      const EClassId owner = findInColor(baseId, color);
      for (const RelENode &n : base_.classNodes(baseId)) {
        RelENode canon = canonicalizeForColor(n, color);
        const auto it = signatures.find(canon);
        if (it != signatures.end()) {
          if (findInColor(it->second, color) != owner) {
            pending.emplace_back(it->second, owner);
          }
        } else {
          signatures.emplace(std::move(canon), owner);
        }
      }
    }

    for (const ColoredNodeRecord &rec : coloredNodes_) {
      if ((rec.colored.validColors & bit) == 0) continue;
      const EClassId owner = findInColor(rec.classId, color);
      RelENode canon = canonicalizeForColor(rec.colored.node, color);
      const auto it = signatures.find(canon);
      if (it != signatures.end()) {
        if (findInColor(it->second, color) != owner) {
          pending.emplace_back(it->second, owner);
        }
      } else {
        signatures.emplace(std::move(canon), owner);
      }
    }

    std::size_t roundMerges = 0;
    for (const auto &pair : pending) {
      const EClassId ra = findInColor(pair.first, color);
      const EClassId rb = findInColor(pair.second, color);
      if (ra != rb) {
        unionInColorInternal(ra, rb, color);
        ++roundMerges;
      }
    }
    totalMerges += roundMerges;
    if (roundMerges == 0) break;
  }

  coloredCongruenceMerges_ += totalMerges;
  return totalMerges;
}

std::size_t ColoredRelEGraph::rebuildAllColors() {
  std::size_t total = 0;
  const std::size_t colorCount = colors_.size();
  for (std::size_t c = 0; c < colorCount; ++c) {
    total += rebuildColor(static_cast<ColorId>(c));
  }
  return total;
}

ColoredEGraphStats ColoredRelEGraph::saturateBaseAndColors(const RelEGraphLimits &limits) {
  const RelEGraphStats baseStats = base_.saturate(limits);
  baseUnions_ += baseStats.unionsApplied;
  syncAllBaseEquivalencesToColors();
  rebuildAllColors();
  return stats();
}

DialectExtractionOutcome ColoredRelEGraph::extractBestForColor(
    EClassId root,
    const LogicalPlan &basePlan,
    ColorId color,
    compiler::DialectProfile target,
    const RelDialectCostModel *customCost) const {
  DialectExtractionOutcome outcome;
  outcome.color = color;
  outcome.target = target;
  outcome.bestCost = std::numeric_limits<double>::infinity();
  outcome.selectedNodes = 0;
  outcome.plan = basePlan;

  if (!isValidColor(color, colors_.size()) || !isValidClassId(root)) {
    return outcome;
  }

  const ColorMask bit = ColorMask{1} << color;
  const std::size_t baseCount = base_.rawClassCount();
  const std::size_t totalSlots = baseCount + extraClassCount_;
  if (totalSlots == 0) return outcome;

  const RelDialectCostModel model =
      customCost ? *customCost : RelDialectCostModel::forDialect(target);

  struct ActiveNodeRef {
    EClassId owner = kInvalidEClass;
    const RelENode *node = nullptr;
  };
  std::vector<ActiveNodeRef> active;
  active.reserve(base_.eNodeCount() + coloredNodes_.size());

  for (std::size_t cid = 0; cid < baseCount; ++cid) {
    const EClassId baseId = static_cast<EClassId>(cid);
    if (base_.find(baseId) != baseId) continue;
    const EClassId owner = findInColor(baseId, color);
    for (const RelENode &n : base_.classNodes(baseId)) {
      active.push_back({owner, &n});
    }
  }
  for (const ColoredNodeRecord &rec : coloredNodes_) {
    if ((rec.colored.validColors & bit) == 0) continue;
    active.push_back({findInColor(rec.classId, color), &rec.colored.node});
  }

  constexpr double kInf = std::numeric_limits<double>::infinity();
  std::vector<double> bestCost(totalSlots, kInf);
  std::vector<const RelENode *> bestNode(totalSlots, nullptr);

  // Iterative fixed-point DP breaks cycles safely across merged e-classes.
  for (std::size_t round = 0; round < totalSlots + 1; ++round) {
    bool changed = false;
    for (const ActiveNodeRef &ref : active) {
      if (!isValidClassId(ref.owner)) continue;
      const std::size_t ownerSlot = denseSlot(ref.owner, baseCount);
      if (ownerSlot >= totalSlots) continue;

      double cost = base_.evaluateNodeCost(*ref.node, model);
      bool valid = true;
      for (EClassId ch : ref.node->children) {
        const EClassId rc = findInColor(ch, color);
        if (!isValidClassId(rc)) {
          valid = false;
          break;
        }
        const std::size_t childSlot = denseSlot(rc, baseCount);
        if (childSlot >= totalSlots || !std::isfinite(bestCost[childSlot])) {
          valid = false;
          break;
        }
        cost += bestCost[childSlot];
      }
      if (valid && cost < bestCost[ownerSlot]) {
        bestCost[ownerSlot] = cost;
        bestNode[ownerSlot] = ref.node;
        changed = true;
      }
    }
    if (!changed) break;
  }

  const EClassId rootCls = findInColor(root, color);
  if (!isValidClassId(rootCls)) return outcome;
  const std::size_t rootSlot = denseSlot(rootCls, baseCount);
  if (rootSlot >= totalSlots || !bestNode[rootSlot] || !std::isfinite(bestCost[rootSlot])) {
    return outcome;
  }

  LogicalPlan out;
  out.program = basePlan.program;
  out.nodes.emplace_back(); // Reserve ID 0.
  out.rex = basePlan.rex;

  const RexArena &srcRex = base_.rexArena();
  std::unordered_map<EClassId, RelId> built;
  std::unordered_map<RexId, RexId> rexCache;

  std::function<RelId(EClassId, std::size_t)> emit =
      [&](EClassId cid, std::size_t depth) -> RelId {
    const EClassId r = findInColor(cid, color);
    const auto it = built.find(r);
    if (it != built.end()) return it->second;
    if (depth > kMaxExportDepth || !isValidClassId(r)) return 0;
    const std::size_t slot = denseSlot(r, baseCount);
    if (slot >= totalSlots || !bestNode[slot]) return 0;

    const RelENode &chosen = *bestNode[slot];
    RelNode rn;
    if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size() &&
        !base_.canExtractNode(chosen)) {
      rn = basePlan.nodes[chosen.sourceRelId];
      rn.inputs.clear();
      for (EClassId ch : chosen.children) {
        const RelId cidOut = emit(ch, depth + 1);
        if (cidOut == 0) return 0;
        rn.inputs.push_back(cidOut);
      }
      out.nodes.push_back(std::move(rn));
      const RelId id = static_cast<RelId>(out.nodes.size() - 1);
      built.emplace(r, id);
      return id;
    }

    rn.kind = chosen.kind;
    rn.join = chosen.join;
    rn.setKind = chosen.setKind;
    rn.distinct = chosen.distinct;
    rn.query = chosen.query;
    rn.table = chosen.tableIndex;

    std::vector<ColumnRef> combinedInputs;
    for (EClassId ch : chosen.children) {
      const RelId cidOut = emit(ch, depth + 1);
      if (cidOut == 0) return 0;
      rn.inputs.push_back(cidOut);
      const auto &co = out.nodes[cidOut].outputs;
      combinedInputs.insert(combinedInputs.end(), co.begin(), co.end());
    }

    if (chosen.kind == RelKind::Scan) {
      if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size()) {
        rn.scanSource = basePlan.nodes[chosen.sourceRelId].scanSource;
        rn.origin = basePlan.nodes[chosen.sourceRelId].origin;
      }
      rn.outputs = chosen.outputs;
    } else if (chosen.kind == RelKind::Filter || chosen.kind == RelKind::Join) {
      rn.outputs = combinedInputs;
      for (RexId p : chosen.predicates) {
        const RexId ep = exportRexFromArena(srcRex, p, out.rex, combinedInputs, rexCache);
        if (ep == 0) return 0;
        rn.rexPredicates.push_back(ep);
      }
    } else if (chosen.kind == RelKind::Project) {
      for (RexId k : chosen.keys) {
        const RexId ek = exportRexFromArena(srcRex, k, out.rex, combinedInputs, rexCache);
        if (ek == 0) return 0;
        rn.rexKeys.push_back(ek);
      }
      if (!chosen.outputs.empty() && chosen.outputs.size() == chosen.keys.size()) {
        rn.outputs = chosen.outputs;
      } else {
        for (std::size_t i = 0; i < chosen.keys.size(); ++i) {
          const RexNode &kn = srcRex.get(chosen.keys[i]);
          if (kn.kind == RexKind::InputRef && kn.inputOrdinal < combinedInputs.size()) {
            rn.outputs.push_back(combinedInputs[kn.inputOrdinal]);
          } else {
            rn.outputs.push_back({chosen.query, 0, "c" + std::to_string(i)});
          }
        }
      }
    } else if (chosen.kind == RelKind::Aggregate) {
      if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size()) {
        rn.rexGroupingSets = basePlan.nodes[chosen.sourceRelId].rexGroupingSets;
        rn.origin = basePlan.nodes[chosen.sourceRelId].origin;
      }
      rn.outputs = chosen.outputs.empty() ? combinedInputs : chosen.outputs;
      for (RexId k : chosen.keys) {
        const RexId ek = exportRexFromArena(srcRex, k, out.rex, combinedInputs, rexCache);
        if (ek == 0) return 0;
        rn.rexKeys.push_back(ek);
      }
    } else if (chosen.kind == RelKind::SetOperation) {
      rn.outputs = chosen.outputs;
    }

    out.nodes.push_back(std::move(rn));
    const RelId id = static_cast<RelId>(out.nodes.size() - 1);
    built.emplace(r, id);
    return id;
  };

  out.root = emit(rootCls, 0);
  if (out.root == 0) return outcome;

  outcome.bestCost = bestCost[rootSlot];
  outcome.selectedNodes = built.size();
  outcome.plan = std::move(out);
  return outcome;
}

std::vector<DialectExtractionOutcome> ColoredRelEGraph::extractBestAcrossDialects(
    EClassId root,
    const LogicalPlan &basePlan,
    const std::vector<compiler::DialectProfile> &targets) const {
  std::vector<DialectExtractionOutcome> results;
  if (targets.empty()) return results;

  ColoredRelEGraph working = *this;
  std::vector<std::pair<ColorId, compiler::DialectProfile>> assignments;
  assignments.reserve(targets.size());

  for (const compiler::DialectProfile &target : targets) {
    ColorId color = kInvalidColor;
    for (const ColorDescriptor &desc : working.colors_) {
      if (desc.kind == ColorKind::TargetDialect &&
          desc.targetDialect.has_value() &&
          *desc.targetDialect == target) {
        color = desc.id;
        break;
      }
    }
    if (color == kInvalidColor) {
      if (working.colors_.size() >= kMaxColors) break;
      const std::string_view profileName = compiler::dialectProfileName(target);
      color = working.registerColor(
          std::string(profileName),
          ColorKind::TargetDialect,
          "Target dialect extraction color",
          target);
    }
    if (color != kInvalidColor) {
      assignments.emplace_back(color, target);
    }
  }

  working.saturateBaseAndColors();

  results.reserve(assignments.size());
  for (const auto &entry : assignments) {
    results.push_back(working.extractBestForColor(root, basePlan, entry.first, entry.second));
  }
  return results;
}

ColoredEGraphStats ColoredRelEGraph::stats() const {
  ColoredEGraphStats st;
  st.colorsRegistered = colors_.size();
  st.baseClasses = base_.eClassCount();
  st.totalColoredNodes = base_.eNodeCount() + coloredNodes_.size();
  st.baseUnions = baseUnions_;
  st.coloredUnions = coloredUnions_;
  st.coloredCongruenceMerges = coloredCongruenceMerges_;
  return st;
}

} // namespace quesail::sql::optimizer
