// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/cost_model.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>

namespace quesail::sql::optimizer {
namespace {

double boundedCost(double n) {
  return std::isfinite(n) ? std::max(0.0, std::min(1e80, n)) : 1e80;
}

std::string normalizeRelationKey(std::string_view name) {
  const std::size_t dot = name.rfind('.');
  const std::string_view bare = (dot == std::string_view::npos) ? name : name.substr(dot + 1);
  std::string out;
  out.reserve(bare.size());
  for (unsigned char c : bare) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

double clampScale(double v) {
  if (!std::isfinite(v) || v <= 0.0) return 1.0;
  return std::clamp(v, 0.001, 1000.0);
}

} // namespace

CostModelContext CostModelContext::fromOptions(const PlannerOptions &options,
                                               const OptimizerDialectPolicy &policy,
                                               std::string relation) {
  CostModelContext ctx;
  ctx.pageBytes = std::max(1.0, options.pageBytes);
  ctx.memoryBytes = std::max(1.0, options.memoryBytes);
  ctx.networkByteCost = std::max(0.0, options.networkByteCost);
  ctx.parallelPartitions = std::max<std::size_t>(1, options.parallelPartitions);
  ctx.scanIoMultiplier = policy.scanIoMultiplier;
  ctx.hashJoinMultiplier = policy.hashJoinMultiplier;
  ctx.supportsHashJoin = policy.supportsHashJoin;
  ctx.supportsMergeJoin = policy.supportsMergeJoin;
  ctx.supportsBitmapOrIndexScan = policy.supportsBitmapOrIndexScan;
  ctx.relationName = std::move(relation);
  ctx.profile = policy.profile;
  return ctx;
}

CostEstimate DefaultCostModel::estimateScan(const CostModelContext &ctx,
                                            double rows,
                                            double rowBytes,
                                            double partitionRatio) const {
  const double ratio = std::clamp(partitionRatio, 0.0, 1.0);
  const double effectiveRows = boundedCost(rows * ratio);
  CostEstimate out;
  out.cpu = boundedCost(effectiveRows * 0.1);
  out.io = effectiveRows <= 0.0
               ? 0.0
               : std::max(1.0, std::ceil(effectiveRows * rowBytes / std::max(1.0, ctx.pageBytes)) *
                                   ctx.scanIoMultiplier);
  out.memory = 0.0;
  return out;
}

CostEstimate DefaultCostModel::estimateIndexLookup(const CostModelContext &ctx,
                                                   double totalRows,
                                                   double accessRows,
                                                   std::size_t filterTerms,
                                                   std::size_t residualCount,
                                                   bool covering) const {
  CostEstimate out;
  const double treeCpu = std::max(1.0, std::log2(std::max(0.0, totalRows) + 1.0));
  const double treeIo = std::max(1.0, std::log2(std::max(2.0, totalRows)) / 4.0);
  if (covering) {
    out.cpu = boundedCost(treeCpu + accessRows * (0.6 + static_cast<double>(residualCount)));
    const double leafPages =
        std::max(1.0, std::ceil(accessRows * 24.0 / std::max(1.0, ctx.pageBytes)));
    out.io = boundedCost(treeIo + leafPages);
  } else {
    out.cpu = boundedCost(treeCpu + accessRows * (1.2 + static_cast<double>(filterTerms)));
    out.io = boundedCost(treeIo + accessRows * 2.0);
  }
  out.memory = 0.0;
  return out;
}

CostEstimate DefaultCostModel::estimateFilter(const CostModelContext &ctx,
                                              double inputRows,
                                              std::size_t predicateCount) const {
  (void)ctx;
  const double terms = static_cast<double>(std::max<std::size_t>(1, predicateCount));
  return CostEstimate{boundedCost(inputRows * terms), 0.0, 0.0};
}

CostEstimate DefaultCostModel::estimateJoin(const CostModelContext &ctx,
                                            PhysicalKind joinKind,
                                            double leftRows,
                                            double leftRowBytes,
                                            double rightRows,
                                            double rightRowBytes,
                                            double outputRows,
                                            std::size_t predicateCount,
                                            bool buildLeft,
                                            double duplicateRunRows) const {
  const double pageBytes = std::max(1.0, ctx.pageBytes);
  const double memBudget = std::max(1.0, ctx.memoryBytes);
  const double terms = static_cast<double>(std::max<std::size_t>(1, predicateCount));
  CostEstimate out;

  if (joinKind == PhysicalKind::HashJoin || joinKind == PhysicalKind::HashSemiJoin ||
      joinKind == PhysicalKind::HashAntiJoin || joinKind == PhysicalKind::HashMarkJoin) {
    const double buildRows = buildLeft ? leftRows : rightRows;
    const double buildBytes = buildLeft ? leftRowBytes : rightRowBytes;
    const double probeRows = buildLeft ? rightRows : leftRows;
    const double probeBytes = buildLeft ? rightRowBytes : leftRowBytes;
    const double bytes = boundedCost(buildRows * buildBytes * 1.3);
    out.memory = bytes;
    out.cpu = boundedCost(((leftRows + rightRows) * 3.0 + outputRows * terms) *
                          ctx.hashJoinMultiplier);
    if (bytes > memBudget) {
      const double passes = 1.0 + std::ceil(std::log2(bytes / memBudget));
      out.io = boundedCost(2.0 * passes * (bytes + probeRows * probeBytes) / pageBytes);
    }
    return out;
  }

  if (joinKind == PhysicalKind::MergeJoin) {
    const double innerBytes = buildLeft ? leftRowBytes : rightRowBytes;
    const double bytes = boundedCost(leftRowBytes + rightRowBytes + duplicateRunRows * innerBytes);
    out.cpu = boundedCost((leftRows + rightRows) * static_cast<double>(predicateCount) + outputRows);
    out.memory = std::min(bytes, memBudget);
    out.io = bytes > memBudget ? boundedCost(2.0 * bytes / pageBytes) : 0.0;
    return out;
  }

  // Nested-loop join variants.
  out.cpu = boundedCost(leftRows * rightRows * terms);
  out.memory = std::min(memBudget, boundedCost(rightRows * rightRowBytes));
  if (rightRows * rightRowBytes > memBudget) {
    out.io = boundedCost(leftRows * std::ceil(rightRows * rightRowBytes / pageBytes));
  }
  return out;
}

CostEstimate DefaultCostModel::estimateAggregate(const CostModelContext &ctx,
                                                 PhysicalKind aggKind,
                                                 double inputRows,
                                                 double outputRows,
                                                 double rowBytes,
                                                 std::size_t keyCount,
                                                 std::size_t groupingSetCount,
                                                 bool inputOrdered) const {
  const double pageBytes = std::max(1.0, ctx.pageBytes);
  const double memBudget = std::max(1.0, ctx.memoryBytes);
  const double keyCpu = inputRows * 0.15 * static_cast<double>(keyCount);
  CostEstimate out;

  if (aggKind == PhysicalKind::SortAggregate) {
    out.cpu = boundedCost(inputRows + keyCpu +
                          (inputOrdered ? 0.0 : inputRows * std::log2(std::max(2.0, inputRows))));
    out.memory = inputOrdered ? rowBytes : boundedCost(inputRows * rowBytes);
    out.io = out.memory > memBudget ? boundedCost(2.0 * out.memory / pageBytes) : 0.0;
    return out;
  }

  const double sets = static_cast<double>(std::max<std::size_t>(1, groupingSetCount));
  out.cpu = boundedCost(inputRows * 2.0 * sets + static_cast<double>(groupingSetCount));
  if (groupingSetCount == 0) out.cpu = boundedCost(out.cpu + keyCpu);
  out.memory = boundedCost(outputRows * std::max(32.0, rowBytes) * 1.5);
  if (out.memory > memBudget) {
    out.io = boundedCost(2.0 * out.memory / pageBytes);
  }
  return out;
}

CostEstimate DefaultCostModel::estimateSort(const CostModelContext &ctx,
                                            double inputRows,
                                            double rowBytes,
                                            bool alreadyOrdered,
                                            double topNCapacity) const {
  if (alreadyOrdered && topNCapacity <= 0.0) {
    return CostEstimate{0.0, 0.0, 0.0};
  }
  const double pageBytes = std::max(1.0, ctx.pageBytes);
  const double memBudget = std::max(1.0, ctx.memoryBytes);
  CostEstimate out;
  if (topNCapacity > 0.0) {
    const double cap = std::max(1.0, std::min(inputRows, topNCapacity));
    out.cpu = boundedCost(inputRows * std::log2(std::max(2.0, cap)));
    out.memory = boundedCost(cap * rowBytes);
    out.io = out.memory > memBudget ? boundedCost(2.0 * inputRows * rowBytes / pageBytes) : 0.0;
    return out;
  }
  out.cpu = boundedCost(inputRows * std::log2(std::max(2.0, inputRows)));
  out.memory = boundedCost(inputRows * rowBytes);
  out.io = out.memory > memBudget ? boundedCost(2.0 * out.memory / pageBytes) : 0.0;
  return out;
}

CostEstimate DefaultCostModel::estimateLimit(const CostModelContext &ctx,
                                             double outputRows) const {
  (void)ctx;
  return CostEstimate{boundedCost(outputRows * 0.01), 0.0, 0.0};
}

CalibratedCostModel::CalibratedCostModel(std::shared_ptr<const ICostModel> base,
                                         Multipliers multipliers)
    : base_(base ? std::move(base) : std::make_shared<DefaultCostModel>()),
      multipliers_(std::move(multipliers)) {}

void CalibratedCostModel::setRelationMultiplier(std::string relationName, double factor) {
  multipliers_.byRelation[normalizeRelationKey(relationName)] = clampScale(factor);
}

void CalibratedCostModel::setOperatorMultiplier(PhysicalKind kind, double factor) {
  multipliers_.byOperator[static_cast<int>(kind)] = clampScale(factor);
}

std::shared_ptr<CalibratedCostModel> CalibratedCostModel::fromExplainFeedback(
    const ExplainFeedback &feedback,
    std::shared_ptr<const ICostModel> base) {
  Multipliers m;
  m.globalCpu = clampScale(feedback.globalSelectivityCalibration);
  for (const auto &tbl : feedback.tables) {
    if (tbl.tableName.empty()) continue;
    double factor = tbl.selectivityScale;
    if (tbl.hasActualRows && tbl.estimatedRows > 0.0 && tbl.observedOutputRows >= 0.0) {
      factor = std::max(0.05, tbl.observedOutputRows) / tbl.estimatedRows;
    }
    m.byRelation[normalizeRelationKey(tbl.tableName)] = clampScale(factor);
  }
  return std::make_shared<CalibratedCostModel>(std::move(base), std::move(m));
}

CostEstimate CalibratedCostModel::applyScale(const CostModelContext &ctx,
                                             PhysicalKind opKind,
                                             CostEstimate raw) const {
  double opScale = 1.0;
  if (const auto it = multipliers_.byOperator.find(static_cast<int>(opKind));
      it != multipliers_.byOperator.end()) {
    opScale = clampScale(it->second);
  }
  double relScale = 1.0;
  if (!ctx.relationName.empty()) {
    if (const auto it = multipliers_.byRelation.find(normalizeRelationKey(ctx.relationName));
        it != multipliers_.byRelation.end()) {
      relScale = clampScale(it->second);
    }
  }
  const double combined = opScale * relScale;
  raw.cpu = boundedCost(raw.cpu * clampScale(multipliers_.globalCpu) * combined);
  raw.io = boundedCost(raw.io * clampScale(multipliers_.globalIo) * combined);
  raw.memory = boundedCost(raw.memory * clampScale(multipliers_.globalMemory) * combined);
  return raw;
}

CostEstimate CalibratedCostModel::estimateScan(const CostModelContext &ctx,
                                               double rows,
                                               double rowBytes,
                                               double partitionRatio) const {
  return applyScale(ctx, PhysicalKind::TableScan,
                    base_->estimateScan(ctx, rows, rowBytes, partitionRatio));
}

CostEstimate CalibratedCostModel::estimateIndexLookup(const CostModelContext &ctx,
                                                      double totalRows,
                                                      double accessRows,
                                                      std::size_t filterTerms,
                                                      std::size_t residualCount,
                                                      bool covering) const {
  return applyScale(ctx, PhysicalKind::IndexScan,
                    base_->estimateIndexLookup(ctx, totalRows, accessRows, filterTerms,
                                               residualCount, covering));
}

CostEstimate CalibratedCostModel::estimateFilter(const CostModelContext &ctx,
                                                 double inputRows,
                                                 std::size_t predicateCount) const {
  return applyScale(ctx, PhysicalKind::Filter,
                    base_->estimateFilter(ctx, inputRows, predicateCount));
}

CostEstimate CalibratedCostModel::estimateJoin(const CostModelContext &ctx,
                                               PhysicalKind joinKind,
                                               double leftRows,
                                               double leftRowBytes,
                                               double rightRows,
                                               double rightRowBytes,
                                               double outputRows,
                                               std::size_t predicateCount,
                                               bool buildLeft,
                                               double duplicateRunRows) const {
  return applyScale(ctx, joinKind,
                    base_->estimateJoin(ctx, joinKind, leftRows, leftRowBytes, rightRows,
                                        rightRowBytes, outputRows, predicateCount, buildLeft,
                                        duplicateRunRows));
}

CostEstimate CalibratedCostModel::estimateAggregate(const CostModelContext &ctx,
                                                    PhysicalKind aggKind,
                                                    double inputRows,
                                                    double outputRows,
                                                    double rowBytes,
                                                    std::size_t keyCount,
                                                    std::size_t groupingSetCount,
                                                    bool inputOrdered) const {
  return applyScale(ctx, aggKind,
                    base_->estimateAggregate(ctx, aggKind, inputRows, outputRows, rowBytes,
                                             keyCount, groupingSetCount, inputOrdered));
}

CostEstimate CalibratedCostModel::estimateSort(const CostModelContext &ctx,
                                               double inputRows,
                                               double rowBytes,
                                               bool alreadyOrdered,
                                               double topNCapacity) const {
  const PhysicalKind kind = (topNCapacity > 0.0) ? PhysicalKind::TopNSort : PhysicalKind::Sort;
  return applyScale(ctx, kind,
                    base_->estimateSort(ctx, inputRows, rowBytes, alreadyOrdered, topNCapacity));
}

CostEstimate CalibratedCostModel::estimateLimit(const CostModelContext &ctx,
                                                double outputRows) const {
  return applyScale(ctx, PhysicalKind::Limit, base_->estimateLimit(ctx, outputRows));
}

CostModelRegistry::CostModelRegistry()
    : defaultModel_(std::make_shared<DefaultCostModel>()) {}

CostModelRegistry &CostModelRegistry::instance() {
  static CostModelRegistry registry;
  return registry;
}

void CostModelRegistry::registerCostModel(compiler::DialectProfile profile,
                                          std::shared_ptr<const ICostModel> model) {
  std::lock_guard<std::mutex> lock(mutex_);
  const ProfileKey key{static_cast<int>(profile.dialect), static_cast<int>(profile.extension)};
  if (!model) {
    models_.erase(key);
    return;
  }
  models_[key] = std::move(model);
}

bool CostModelRegistry::unregisterCostModel(compiler::DialectProfile profile) {
  std::lock_guard<std::mutex> lock(mutex_);
  const ProfileKey key{static_cast<int>(profile.dialect), static_cast<int>(profile.extension)};
  return models_.erase(key) > 0;
}

std::shared_ptr<const ICostModel>
CostModelRegistry::resolveCostModel(compiler::DialectProfile profile) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const ProfileKey exact{static_cast<int>(profile.dialect), static_cast<int>(profile.extension)};
  if (const auto it = models_.find(exact); it != models_.end()) {
    return it->second;
  }
  const ProfileKey base{static_cast<int>(profile.dialect),
                        static_cast<int>(compiler::SqlExtension::None)};
  if (const auto it = models_.find(base); it != models_.end()) {
    return it->second;
  }
  return defaultModel_;
}

std::size_t CostModelRegistry::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return models_.size();
}

void CostModelRegistry::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  models_.clear();
}

} // namespace quesail::sql::optimizer
