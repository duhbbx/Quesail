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

bool eqIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

double clampSelectivity(double s) {
  if (!std::isfinite(s)) return 0.1;
  return std::clamp(s, 1e-6, 1.0);
}

} // namespace

const ColumnStats *TableStats::findColumn(std::string_view columnName) const {
  for (const auto &col : columns) {
    if (eqIgnoreCase(col.name, columnName)) return &col;
  }
  return nullptr;
}

const IndexStats *TableStats::findIndex(std::string_view indexName) const {
  for (const auto &idx : indexes) {
    if (eqIgnoreCase(idx.name, indexName)) return &idx;
  }
  return nullptr;
}

TableStats TableStats::fromTableStatistics(const TableStatistics &src) {
  TableStats out;
  out.name = src.name;
  out.rows = std::max(0.0, src.rows);
  out.averageRowBytes = src.averageRowBytes > 0.0 ? src.averageRowBytes : 64.0;
  out.columns.reserve(src.columns.size());
  for (const auto &c : src.columns) {
    ColumnStats cs;
    cs.name = c.name;
    cs.ndv = c.distinct.has_value() ? std::max(0.0, *c.distinct) : 0.0;
    cs.nullFraction = c.nullFraction.has_value()
                          ? std::clamp(*c.nullFraction, 0.0, 1.0)
                          : 0.0;
    cs.averageBytes = c.averageBytes.has_value() && *c.averageBytes > 0.0
                          ? *c.averageBytes
                          : 8.0;
    cs.mcv = c.mcv;
    cs.histogram.reserve(c.histogram.size());
    for (const auto &b : c.histogram) {
      EquiHeightBucket eb;
      eb.lower = b.lower;
      eb.upper = b.upper;
      eb.frequency = std::max(0.0, b.frequency);
      eb.distinct = std::max(1.0, b.distinct);
      cs.histogram.push_back(eb);
    }
    if (!cs.histogram.empty()) {
      cs.minValue = cs.histogram.front().lower;
      cs.maxValue = cs.histogram.back().upper;
      for (const auto &b : cs.histogram) {
        if (b.lower < cs.minValue) cs.minValue = b.lower;
        if (b.upper > cs.maxValue) cs.maxValue = b.upper;
      }
      cs.hasMinMax = std::isfinite(cs.minValue) && std::isfinite(cs.maxValue) &&
                     cs.maxValue >= cs.minValue;
    }
    out.columns.push_back(std::move(cs));
  }
  out.indexes.reserve(src.indexes.size());
  for (const auto &idx : src.indexes) {
    IndexStats is;
    is.name = idx.name;
    is.columns = idx.columns;
    is.unique = idx.unique;
    is.pages = idx.pages.has_value() ? std::max(0.0, *idx.pages) : 0.0;
    is.includeColumns = idx.includeColumns;
    out.indexes.push_back(std::move(is));
  }
  return out;
}

TableStatistics TableStats::toTableStatistics() const {
  TableStatistics out;
  out.name = name;
  out.rows = std::max(0.0, rows);
  out.averageRowBytes = averageRowBytes > 0.0 ? averageRowBytes : 64.0;
  out.source = StatisticsSource::Manual;
  out.columns.reserve(columns.size());
  for (const auto &cs : columns) {
    ColumnStatistics c;
    c.name = cs.name;
    if (cs.ndv > 0.0) c.distinct = cs.ndv;
    c.nullFraction = std::clamp(cs.nullFraction, 0.0, 1.0);
    if (cs.averageBytes > 0.0) c.averageBytes = cs.averageBytes;
    c.mcv = cs.mcv;
    c.histogram.reserve(cs.histogram.size());
    for (const auto &eb : cs.histogram) {
      HistogramBucket b;
      b.lower = eb.lower;
      b.upper = eb.upper;
      b.frequency = std::max(0.0, eb.frequency);
      b.distinct = std::max(1.0, eb.distinct);
      c.histogram.push_back(b);
    }
    out.columns.push_back(std::move(c));
  }
  out.indexes.reserve(indexes.size());
  for (const auto &is : indexes) {
    IndexStatistics idx;
    idx.name = is.name;
    idx.columns = is.columns;
    idx.unique = is.unique;
    if (is.pages > 0.0) idx.pages = is.pages;
    idx.includeColumns = is.includeColumns;
    out.indexes.push_back(std::move(idx));
  }
  return out;
}

double estimateEqualitySelectivity(const ColumnStats &col,
                                   double tableRows,
                                   std::string_view literalValue) {
  const double nonNull = 1.0 - std::clamp(col.nullFraction, 0.0, 1.0);
  if (nonNull <= 0.0) return 0.0;

  if (!literalValue.empty() && !col.mcv.empty()) {
    double mcvFreqSum = 0.0;
    for (const auto &entry : col.mcv) {
      mcvFreqSum += std::max(0.0, entry.frequency);
      if (entry.value == literalValue) {
        return clampSelectivity(entry.frequency);
      }
    }
    const double remainingFreq = std::max(0.0, nonNull - mcvFreqSum);
    const double remainingNdv = std::max(1.0, col.ndv - static_cast<double>(col.mcv.size()));
    if (col.ndv > 0.0) {
      return clampSelectivity(remainingFreq / remainingNdv);
    }
  }

  double ndv = col.ndv;
  if (ndv <= 0.0) {
    // No NDV known: fall back to conservative 10% (or row-bounded) selectivity.
    if (tableRows > 0.0 && tableRows < 10.0) {
      return clampSelectivity(nonNull / tableRows);
    }
    return clampSelectivity(nonNull * 0.1);
  }
  if (tableRows > 0.0) {
    ndv = std::min(ndv, tableRows);
  }
  return clampSelectivity(nonNull / std::max(1.0, ndv));
}

double estimateRangeSelectivity(const ColumnStats &col,
                                std::optional<double> lower,
                                bool lowerInclusive,
                                std::optional<double> upper,
                                bool upperInclusive) {
  const double nonNull = 1.0 - std::clamp(col.nullFraction, 0.0, 1.0);
  if (nonNull <= 0.0) return 0.0;
  if (!lower.has_value() && !upper.has_value()) return nonNull;
  if (lower.has_value() && upper.has_value()) {
    if (*lower > *upper) return 0.0;
    if (*lower == *upper) {
      if (!lowerInclusive || !upperInclusive) return 0.0;
      return estimateEqualitySelectivity(col, 0.0, {});
    }
  }

  if (!col.histogram.empty()) {
    double totalFreq = 0.0;
    double matchedFreq = 0.0;
    for (const auto &b : col.histogram) {
      if (b.frequency <= 0.0 || !std::isfinite(b.lower) || !std::isfinite(b.upper)) continue;
      totalFreq += b.frequency;
      const double bLo = b.lower;
      const double bHi = std::max(b.lower, b.upper);
      if (lower.has_value() && (*lower > bHi || (!lowerInclusive && *lower == bHi))) {
        continue;
      }
      if (upper.has_value() && (*upper < bLo || (!upperInclusive && *upper == bLo))) {
        continue;
      }
      if (bHi <= bLo) {
        // Point bucket: either fully matched or skipped above.
        matchedFreq += b.frequency;
        continue;
      }
      const double effLo = lower.has_value() ? std::max(bLo, *lower) : bLo;
      const double effHi = upper.has_value() ? std::min(bHi, *upper) : bHi;
      if (effHi < effLo) continue;
      double frac = (effHi - effLo) / (bHi - bLo);
      if (effLo == effHi) {
        if (effLo > bLo && effHi < bHi && lowerInclusive && upperInclusive) {
          frac = 1.0 / std::max(1.0, b.distinct);
        } else {
          continue;
        }
      }
      matchedFreq += b.frequency * std::clamp(frac, 0.0, 1.0);
    }
    if (totalFreq > 0.0) {
      const double normalized = std::clamp(matchedFreq / totalFreq, 0.0, 1.0);
      return std::clamp(nonNull * normalized, 1e-6, 1.0);
    }
  }

  if (col.hasMinMax && col.maxValue > col.minValue) {
    const double effLo = lower.has_value() ? std::max(col.minValue, *lower) : col.minValue;
    const double effHi = upper.has_value() ? std::min(col.maxValue, *upper) : col.maxValue;
    if (effHi < effLo) return 0.0;
    if (effHi == effLo) return estimateEqualitySelectivity(col, 0.0, {});
    const double frac = std::clamp((effHi - effLo) / (col.maxValue - col.minValue), 0.0, 1.0);
    return std::clamp(nonNull * frac, 1e-6, 1.0);
  }

  // Fallback when no histogram or min/max bounds exist.
  const double base = (lower.has_value() && upper.has_value()) ? 0.15 : 0.33;
  return std::clamp(nonNull * base, 1e-6, 1.0);
}

double estimateJoinCardinality(double leftRows,
                               double rightRows,
                               double leftNdv,
                               double rightNdv,
                               double fallbackSelectivity) {
  const double l = std::max(0.0, leftRows);
  const double r = std::max(0.0, rightRows);
  if (l <= 0.0 || r <= 0.0) return 0.0;
  const double prod = l * r;
  double card = 0.0;
  if (leftNdv > 0.0 && rightNdv > 0.0 && std::isfinite(leftNdv) && std::isfinite(rightNdv)) {
    const double denom = std::max(1.0, std::max(leftNdv, rightNdv));
    card = prod / denom;
  } else if (leftNdv > 0.0 && std::isfinite(leftNdv)) {
    card = prod / std::max(1.0, leftNdv);
  } else if (rightNdv > 0.0 && std::isfinite(rightNdv)) {
    card = prod / std::max(1.0, rightNdv);
  } else {
    card = prod * clampSelectivity(fallbackSelectivity);
  }
  return std::clamp(card, 0.0, 1e18);
}

double estimateIndexSelectivity(const TableStats &table,
                                const IndexStats &index,
                                std::size_t equalityPrefixCols,
                                bool hasRangeOnNextCol,
                                double rangeSelectivity) {
  if (index.columns.empty()) return 1.0;
  const std::size_t eqCount = std::min(equalityPrefixCols, index.columns.size());
  if (index.unique && eqCount == index.columns.size() && !hasRangeOnNextCol) {
    return table.rows > 0.0 ? clampSelectivity(1.0 / table.rows) : 1e-6;
  }
  double sel = 1.0;
  for (std::size_t i = 0; i < eqCount; ++i) {
    if (const ColumnStats *cs = table.findColumn(index.columns[i])) {
      sel *= estimateEqualitySelectivity(*cs, table.rows, {});
    } else {
      sel *= 0.1;
    }
  }
  if (hasRangeOnNextCol && eqCount < index.columns.size()) {
    sel *= clampSelectivity(rangeSelectivity);
  }
  return clampSelectivity(sel);
}

double estimateIndexAccessRows(const TableStats &table,
                               const IndexStats &index,
                               std::size_t equalityPrefixCols,
                               bool hasRangeOnNextCol,
                               double rangeSelectivity) {
  if (table.rows <= 0.0) return 0.0;
  const double sel = estimateIndexSelectivity(
      table, index, equalityPrefixCols, hasRangeOnNextCol, rangeSelectivity);
  return std::clamp(table.rows * sel, 1.0, table.rows);
}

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
